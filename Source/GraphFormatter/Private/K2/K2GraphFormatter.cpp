/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2GraphFormatter.h"

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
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
#include "GraphEditor.h"
#include "GraphFormatterChoices.h"
#include "GraphFormattingStyle.h"
#include "HAL/IConsoleManager.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2CommentFrames.h"
#include "K2/K2ExecutionSpine.h"
#include "K2/K2Geometry.h"
#include "K2/K2InputWire.h"
#include "K2/K2LayoutCore.h"
#include "K2/K2PackageDirtyState.h"
#include "K2/K2ReadabilityScore.h"
#include "K2/K2RerouteCleanup.h"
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
#include "Templates/ValueOrError.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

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

[[nodiscard]]
constexpr double SteppedRow(const double FirstY, const double StepY, const int32 Row)
{ return FirstY + StepY * static_cast<double>(Row); }

enum class EWirePaths : uint8
{
	Current,
	Planned,
};

enum class EHorizontalSpacingGrowth : uint8
{
	Limited,
	Broad,
};

enum class ELayoutIntent : uint8
{
	Canonical,
	PreserveHuman,
};

enum class EReadabilityImprovement : uint8
{
	Optional,
	Required,
};

enum class ELaneEdges : uint8
{
	Ordinary,
	Column,
};

enum class EUnclearLane : uint8
{
	Reject,
	Accept,
};

enum class ELaneClearance : uint8
{
	Clear,
	Blocked,
};

enum class ELaneSide : uint8
{
	Below,
	Above,
};

enum class ELaneCorner : uint8
{
	Without,
	With,
};

enum class EMeasurement : uint8
{
	Complete,
	Incomplete,
};

enum class ECurrentPositions : uint8
{
	Respect,
	Ignore,
};

[[nodiscard]]
EWireCheckShape WireCheckShapeOf(const FGraphFormattingStyle& Style)
{ return Style.bStraightWireModel ? EWireCheckShape::Straight : EWireCheckShape::Spline; }

constexpr const TCHAR* UndoUnavailableMessage =
	TEXT("Format was refused because the editor is not recording Undo right now, for example while it loads a package. ")
		TEXT("Nothing was changed.");

[[nodiscard]]
FGuid GetTopTransactionId()
{
	if (GEditor == nullptr || GEditor->Trans == nullptr) { return FGuid(); }
	return GEditor->Trans->GetUndoContext(false).TransactionId;
}

enum class EOwnUndo : uint8
{
	Undone,
	NothingRecorded,
	Failed,
};

// WHY: UTransBuffer::End drops a transaction that recorded no change, so the top entry can be an earlier edit.
[[nodiscard]]
EOwnUndo UndoOwnTransaction(TOptional<FScopedTransaction>& Transaction, const FGuid& TransactionId)
{
	Transaction.Reset();
	if (GEditor == nullptr || GEditor->Trans == nullptr || !TransactionId.IsValid()) { return EOwnUndo::Failed; }
	if (GetTopTransactionId() != TransactionId) { return EOwnUndo::NothingRecorded; }
	return GEditor->Trans->Undo(false) ? EOwnUndo::Undone : EOwnUndo::Failed;
}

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
	FString TapOfKey;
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
	FString TapOfKey;
};

struct FPlannedAdapterNode
{
	UEdGraphNode* Node = nullptr;
	FVector2D Position = FVector2D::ZeroVector;
	FVector2D Size = FVector2D(FallbackNodeWidth, FallbackNodeHeight);
	int32 ComponentIndex = INDEX_NONE;
	int32 ExecutionRank = INDEX_NONE;
	bool bPreserveAuthoredRerouteChannel = false;
	TArray<int32> SliceKey;
};

struct FNodePositionChange
{
	UEdGraphNode* Node = nullptr;
	FVector2D Position = FVector2D::ZeroVector;
};

enum class ECommentVisit : uint8
{
	NotVisited,
	InProgress,
	Done,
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
	ECommentVisit Visit = ECommentVisit::NotVisited;
};

struct FCommentBoundsChange
{
	UEdGraphNode_Comment* Comment = nullptr;
	FBox2D Bounds = FBox2D(EForceInit::ForceInit);
};

struct FReadabilityMetrics
{
	int32 OverlapPairCount = 0;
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

enum class EReadabilityBudget : uint8
{
	Within,
	Exhausted,
};

struct FReadabilityWorkBudget
{
	int64 Remaining = 0;

	explicit FReadabilityWorkBudget(const int32 WorkBudget)
		: Remaining(FMath::Max(0, WorkBudget))
	{
	}

	[[nodiscard]]
	EReadabilityBudget Charge(const int64 Work)
	{
		if (Work < 0 || Work > Remaining) { return EReadabilityBudget::Exhausted; }
		Remaining -= Work;
		return EReadabilityBudget::Within;
	}
};

struct FMeasuredWirePath
{
	FString Key;
	FString LaneNetKey;
	UEdGraphNode* OutputNode = nullptr;
	UEdGraphNode* InputNode = nullptr;
	const UEdGraphPin* OutputPin = nullptr;
	const UEdGraphPin* InputPin = nullptr;
	TArray<FVector2D> RenderedPoints;
	FBox2D RenderedBounds = FBox2D(EForceInit::ForceInit);
	bool bExecution = false;
	bool bInputWire = false;
};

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

struct FPlannedEdgeAnchors
{
	FVector2D Output;
	FVector2D Input;
};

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

struct FKnotContact
{
	const FAdapterNodeRecord* Knot = nullptr;
	const UEdGraphNode* Semantic = nullptr;
};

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

class FKnotContactProbe
{
public:
	FKnotContactProbe(
		const TMap<const UEdGraphPin*, FAdapterPinRecord>& InPinRecords, const TMap<UEdGraphNode*, FVector2D>& InPositions
	)
		: PinRecords(InPinRecords)
		, Positions(InPositions)
	{
	}

	[[nodiscard]]
	bool IsPinAligned(const FKnotContact& Contact) const
	{
		const FVector2D* KnotPosition = Positions.Find(Contact.Knot->Node);
		if (KnotPosition == nullptr) { return false; }
		return Contact.Knot->Node->Pins.ContainsByPredicate(
			[this, KnotPosition, &Contact](const UEdGraphPin* KnotPin)
			{ return KnotPin != nullptr && IsKnotPinAligned(*KnotPin, *KnotPosition, *Contact.Semantic); }
		);
	}

private:
	[[nodiscard]]
	double KnotPinAnchorX(const UEdGraphPin& KnotPin, const FVector2D& KnotPosition) const
	{
		const FAdapterPinRecord* Record = PinRecords.Find(&KnotPin);
		return KnotPosition.X + (Record != nullptr ? Record->Offset.X : RerouteKnotWidth * 0.5);
	}

	[[nodiscard]]
	bool IsKnotPinAligned(const UEdGraphPin& KnotPin, const FVector2D& KnotPosition, const UEdGraphNode& Semantic) const
	{
		const double AnchorX = KnotPinAnchorX(KnotPin, KnotPosition);
		return KnotPin.LinkedTo.ContainsByPredicate(
			[this, &KnotPin, &Semantic, AnchorX](const UEdGraphPin* LinkedPin)
			{
				if (!IsOppositePinOn(LinkedPin, KnotPin, Semantic)) { return false; }
				const TOptional<FVector2D> SemanticAnchor = PlannedPinAnchor(*LinkedPin, PinRecords, Positions);
				return SemanticAnchor.IsSet() && FMath::IsNearlyEqual(AnchorX, SemanticAnchor->X, ReadabilityEpsilon);
			}
		);
	}

	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
};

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

struct FReadabilityLayout
{
	TConstArrayView<FAdapterNodeRecord> Nodes;
	TConstArrayView<FAdapterEdgeRecord> Edges;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
};

struct FReadabilityLimits
{
	int32 WorkBudget = 0;
	double MinimumPreferredExecutionGap = 0.0;
	EWirePaths WireRoutes = EWirePaths::Current;
	EWireCheckShape WireCheckShape = EWireCheckShape::Spline;
};

struct FMeasuredNode
{
	const FAdapterNodeRecord* Record = nullptr;
	FBox2D Bounds;
};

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

class FNodeReadabilityMeter
{
public:
	FNodeReadabilityMeter(
		const FReadabilityLayout& Layout,
		const double InMinimumHorizontalGap,
		FReadabilityWorkBudget& InWorkBudget,
		FReadabilityMetrics& InMetrics
	)
		: Nodes(Layout.Nodes)
		, PinRecords(Layout.PinRecords)
		, Positions(Layout.Positions)
		, MinimumHorizontalGap(InMinimumHorizontalGap)
		, WorkBudget(InWorkBudget)
		, Metrics(InMetrics)
	{
	}

	void Measure()
	{
		Metrics.MeasuredNodeCount = Nodes.Num();
		for (int32 FirstIndex = 0; FirstIndex < Nodes.Num(); ++FirstIndex)
		{
			const TOptional<FMeasuredNode> First = MeasuredAt(FirstIndex);
			if (!First.IsSet()) { continue; }
			if (MeasureLaterPairs(*First, FirstIndex) == EReadabilityBudget::Exhausted)
			{
				Metrics.bWorkBudgetExhausted = true;
				return;
			}
		}
	}

private:
	[[nodiscard]]
	TOptional<FMeasuredNode> MeasuredAt(const int32 Index) const
	{
		const FVector2D* Position = Positions.Find(Nodes[Index].Node);
		if (Position == nullptr) { return {}; }
		return FMeasuredNode{ &Nodes[Index], MakeNodeBox(*Position, Nodes[Index].Size) };
	}

	[[nodiscard]]
	EReadabilityBudget MeasureLaterPairs(const FMeasuredNode& First, const int32 FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Nodes.Num(); ++SecondIndex)
		{
			const TOptional<FMeasuredNode> Second = MeasuredAt(SecondIndex);
			if (!Second.IsSet()) { continue; }
			if (WorkBudget.Charge(1) == EReadabilityBudget::Exhausted) { return EReadabilityBudget::Exhausted; }
			MeasurePair(First, *Second);
		}
		return EReadabilityBudget::Within;
	}

	void MeasurePair(const FMeasuredNode& First, const FMeasuredNode& Second)
	{
		if (HasPositiveAreaIntersection(First.Bounds, Second.Bounds, ReadabilityEpsilon)
			&& !IsPinAlignedRerouteTerminalContact(*First.Record, *Second.Record, PinRecords, Positions))
		{
			RecordOverlap(First, Second);
			return;
		}
		RecordNarrowGap(First, Second);
	}

	void RecordOverlap(const FMeasuredNode& First, const FMeasuredNode& Second)
	{
		++Metrics.OverlapPairCount;
		Metrics.OverlapPairs.Add(PairKey(First, Second));
		Metrics.VisibleOverlapPairCount += IsVisibleNodeOverlap(First, Second) ? 1 : 0;
	}

	void RecordNarrowGap(const FMeasuredNode& First, const FMeasuredNode& Second)
	{
		if (IsKnotRecord(First) || IsKnotRecord(Second)) { return; }
		if (InputStackRelation(*First.Record->Node, *Second.Record->Node) == EInputStackRelation::Shared) { return; }
		if (!VerticalRangesOverlap(First.Bounds, Second.Bounds)) { return; }
		if (HorizontalGapBetween(First.Bounds, Second.Bounds) < MinimumHorizontalGap - ReadabilityEpsilon)
		{
			Metrics.InsufficientHorizontalNodeGaps.Add(PairKey(First, Second));
		}
	}

	[[nodiscard]]
	static FString PairKey(const FMeasuredNode& First, const FMeasuredNode& Second)
	{ return First.Record->Key + TEXT("|") + Second.Record->Key; }

	TConstArrayView<FAdapterNodeRecord> Nodes;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	double MinimumHorizontalGap = 0.0;
	FReadabilityWorkBudget& WorkBudget;
	FReadabilityMetrics& Metrics;
};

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

class FPhysicalWireNodeMeter
{
public:
	FPhysicalWireNodeMeter(
		const UEdGraph& InGraph,
		const FGraphGeometrySnapshot& InGeometry,
		const TMap<UEdGraphNode*, FVector2D>& InPositions,
		const EWireCheckShape InWireCheckShape,
		const int32 WorkBudget,
		const TMap<FString, TArray<FVector2D>>* InPlannedRouteOverrides
	)
		: Graph(InGraph)
		, Geometry(InGeometry)
		, Positions(InPositions)
		, WireCheckShape(InWireCheckShape)
		, PlannedRouteOverrides(InPlannedRouteOverrides)
		, RemainingWork(WorkBudget)
	{
	}

	[[nodiscard]]
	FPhysicalWireNodeMetrics Measure() &&
	{
		CollectNodes();
		if (MeasureAllWires() == EReadabilityBudget::Exhausted) { Metrics.bWorkBudgetExhausted = true; }
		return MoveTemp(Metrics);
	}

private:
	struct FWireEnds
	{
		UEdGraphNode* OutputNode = nullptr;
		UEdGraphNode* InputNode = nullptr;
		FVector2D OutputAnchor = FVector2D::ZeroVector;
		FVector2D InputAnchor = FVector2D::ZeroVector;
		FString EdgeKey;
		bool bExecution = false;
		bool bRerouted = false;
	};

	void CollectNodes()
	{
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
	}

	[[nodiscard]]
	EReadabilityBudget MeasureAllWires()
	{
		for (UEdGraphNode* OutputNode : Nodes)
		{
			for (const UEdGraphPin* OutputPin : OutputNode->Pins)
			{
				if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
				if (MeasureOutputPin(*OutputNode, *OutputPin) == EReadabilityBudget::Exhausted)
				{
					return EReadabilityBudget::Exhausted;
				}
			}
		}
		return EReadabilityBudget::Within;
	}

	[[nodiscard]]
	EReadabilityBudget MeasureOutputPin(UEdGraphNode& OutputNode, const UEdGraphPin& OutputPin)
	{
		for (const UEdGraphPin* LinkedPin : OutputPin.LinkedTo)
		{
			if (LinkedPin == nullptr)
			{
				Metrics.bMeasurementIncomplete = true;
				continue;
			}
			for (const FResolvedPhysicalWirePath& Path : ResolvePaths(*LinkedPin))
			{
				if (MeasurePath(OutputNode, OutputPin, Path) == EReadabilityBudget::Exhausted)
				{
					return EReadabilityBudget::Exhausted;
				}
			}
		}
		return EReadabilityBudget::Within;
	}

	[[nodiscard]]
	TArray<FResolvedPhysicalWirePath> ResolvePaths(const UEdGraphPin& LinkedPin)
	{
		TSet<const UEdGraphPin*> Traversal;
		TArray<FVector2D> ExistingWaypoints;
		TArray<FResolvedPhysicalWirePath> LogicalPaths;
		EMeasurement PathMeasurement = EMeasurement::Complete;
		ResolvePhysicalWirePaths(LinkedPin, Geometry, Positions, Traversal, ExistingWaypoints, LogicalPaths, PathMeasurement);
		if (PathMeasurement == EMeasurement::Incomplete) { Metrics.bMeasurementIncomplete = true; }
		return LogicalPaths;
	}

	[[nodiscard]]
	EReadabilityBudget MeasurePath(UEdGraphNode& OutputNode, const UEdGraphPin& OutputPin, const FResolvedPhysicalWirePath& Path)
	{
		TOptional<FWireEnds> Ends = ResolveEnds(OutputNode, OutputPin, Path.InputPin);
		if (!Ends.IsSet())
		{
			Metrics.bMeasurementIncomplete = true;
			return EReadabilityBudget::Within;
		}
		if (MeasuredWireKeys.Contains(Ends->EdgeKey)) { return EReadabilityBudget::Within; }
		MeasuredWireKeys.Add(Ends->EdgeKey);
		const TArray<FVector2D> LogicalPoints = LogicalPointsOf(Ends.GetValue(), Path.Waypoints);
		Ends->bRerouted = LogicalPoints.Num() > 2;
		const TArray<FVector2D> RenderedPoints = FK2RerouteRouter::BuildCheckPolyline(
			LogicalPoints,
			WireCheckShape,
			FWireEndTangents{ PhysicalKnotTangentOf(Ends->OutputNode, Geometry, Positions),
							  PhysicalKnotTangentOf(Ends->InputNode, Geometry, Positions) }
		);
		if (RemainingWork.Charge(RenderedPoints.Num()) == EReadabilityBudget::Exhausted)
		{
			return EReadabilityBudget::Exhausted;
		}
		++Metrics.MeasuredWirePathCount;
		if (IsInputWire(OutputPin, *Path.InputPin)) { return EReadabilityBudget::Within; }
		return MeasureObstacles(Ends.GetValue(), RenderedPoints);
	}

	[[nodiscard]]
	TOptional<FWireEnds> ResolveEnds(UEdGraphNode& OutputNode, const UEdGraphPin& OutputPin, const UEdGraphPin* InputPin) const
	{
		UEdGraphNode* InputNode = InputPin != nullptr ? InputPin->GetOwningNodeUnchecked() : nullptr;
		const int32 OutputPinOrdinal = FindPinOrdinal(OutputPin);
		const int32 InputPinOrdinal = InputPin != nullptr ? FindPinOrdinal(*InputPin) : INDEX_NONE;
		if (InputPin == nullptr || InputPin->Direction != EGPD_Input || InputNode == nullptr
			|| InputNode->GetGraph() != &Graph || OutputPinOrdinal == INDEX_NONE || InputPinOrdinal == INDEX_NONE)
		{
			return {};
		}
		const TOptional<FVector2D> OutputAnchor = PhysicalPinAnchor(OutputPin, Geometry, Positions);
		const TOptional<FVector2D> InputAnchor = PhysicalPinAnchor(*InputPin, Geometry, Positions);
		if (!OutputAnchor.IsSet() || !InputAnchor.IsSet()) { return {}; }
		FWireEnds Ends;
		Ends.OutputNode = &OutputNode;
		Ends.InputNode = InputNode;
		Ends.OutputAnchor = OutputAnchor.GetValue();
		Ends.InputAnchor = InputAnchor.GetValue();
		Ends.bExecution = IsExecutionPin(OutputPin) && IsExecutionPin(*InputPin);
		Ends.EdgeKey = FString::Printf(
			TEXT("%s:%s/%s->%s/%s"),
			Ends.bExecution ? TEXT("E") : TEXT("D"),
			*MakeStableNodeKey(Graph, OutputNode),
			*MakeStablePinKey(OutputPin, OutputPinOrdinal),
			*MakeStableNodeKey(Graph, *InputNode),
			*MakeStablePinKey(*InputPin, InputPinOrdinal)
		);
		return Ends;
	}

	[[nodiscard]]
	TArray<FVector2D> LogicalPointsOf(const FWireEnds& Ends, const TArray<FVector2D>& Waypoints) const
	{
		const TArray<FVector2D>* Override = PlannedRouteOverrides != nullptr ? PlannedRouteOverrides->Find(Ends.EdgeKey)
																			 : nullptr;
		TArray<FVector2D> Points;
		Points.Add(Ends.OutputAnchor);
		Points.Append(Override != nullptr ? *Override : Waypoints);
		Points.Add(Ends.InputAnchor);
		return Points;
	}

	[[nodiscard]]
	EReadabilityBudget MeasureObstacles(const FWireEnds& Ends, const TConstArrayView<FVector2D> RenderedPoints)
	{
		for (UEdGraphNode* ObstacleNode : Nodes)
		{
			if (ObstacleNode == Ends.OutputNode || ObstacleNode == Ends.InputNode) { continue; }
			const FVector2D* ObstaclePosition = Positions.Find(ObstacleNode);
			if (ObstaclePosition == nullptr)
			{
				Metrics.bMeasurementIncomplete = true;
				continue;
			}
			const FBox2D ObstacleBounds = MakeNodeBox(*ObstaclePosition, ResolveNodeSize(*ObstacleNode, Geometry));
			if (MeasureObstacle(Ends, RenderedPoints, *ObstacleNode, ObstacleBounds) == EReadabilityBudget::Exhausted)
			{
				return EReadabilityBudget::Exhausted;
			}
		}
		return EReadabilityBudget::Within;
	}

	[[nodiscard]]
	EReadabilityBudget MeasureObstacle(
		const FWireEnds& Ends, const TConstArrayView<FVector2D> RenderedPoints, const UEdGraphNode& Obstacle, const FBox2D& ObstacleBounds
	)
	{
		for (int32 PointIndex = 1; PointIndex < RenderedPoints.Num(); ++PointIndex)
		{
			if (RemainingWork.Charge(1) == EReadabilityBudget::Exhausted) { return EReadabilityBudget::Exhausted; }
			if (!SegmentIntersectsBoxInterior(RenderedPoints[PointIndex - 1], RenderedPoints[PointIndex], ObstacleBounds))
			{
				continue;
			}
			AddHit(Ends, Obstacle, ObstacleBounds);
			break;
		}
		return EReadabilityBudget::Within;
	}

	void AddHit(const FWireEnds& Ends, const UEdGraphNode& Obstacle, const FBox2D& ObstacleBounds)
	{
		const FString HitKey = Ends.EdgeKey + TEXT("|") + MakeStableNodeKey(Graph, Obstacle);
		Metrics.WiresThroughNodes.Add(HitKey);
		FPhysicalWireNodeHit& Hit = Metrics.Hits.AddDefaulted_GetRef();
		Hit.Key = HitKey;
		Hit.OutputNode = Ends.OutputNode;
		Hit.InputNode = Ends.InputNode;
		Hit.Obstacle = &Obstacle;
		Hit.OutputAnchor = Ends.OutputAnchor;
		Hit.InputAnchor = Ends.InputAnchor;
		Hit.ObstacleBounds = ObstacleBounds;
		Hit.bExecution = Ends.bExecution;
		Hit.bRerouted = Ends.bRerouted;
	}

	const UEdGraph& Graph;
	const FGraphGeometrySnapshot& Geometry;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	const EWireCheckShape WireCheckShape;
	const TMap<FString, TArray<FVector2D>>* PlannedRouteOverrides;
	FReadabilityWorkBudget RemainingWork;
	FPhysicalWireNodeMetrics Metrics;
	TArray<UEdGraphNode*> Nodes;
	TSet<FString> MeasuredWireKeys;
};

[[nodiscard]]
FPhysicalWireNodeMetrics MeasurePhysicalWireNodeIntersections(
	const UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const EWireCheckShape WireCheckShape,
	const int32 WorkBudget,
	const TMap<FString, TArray<FVector2D>>* PlannedRouteOverrides = nullptr
)
{
	return FPhysicalWireNodeMeter(Graph, Geometry, Positions, WireCheckShape, WorkBudget, PlannedRouteOverrides).Measure();
}

struct FPolylinePair
{
	TConstArrayView<FVector2D> First;
	TConstArrayView<FVector2D> Second;
	TConstArrayView<FVector2D> IgnoredSharedTerminals;
};

struct FPolylineHit
{
	int32 Segment = 0;
	double Parameter = 0.0;
	FVector2D Point = FVector2D::ZeroVector;
};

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

class FWeaveProbe
{
public:
	FWeaveProbe(const TConstArrayView<FVector2D> InSecond, const double InWeaveDistance)
		: Second(InSecond)
		, WeaveDistance(InWeaveDistance)
		, WeaveDistanceSquared(InWeaveDistance * InWeaveDistance)
	{
	}

	[[nodiscard]]
	bool StaysNearSecond(const TConstArrayView<FVector2D> Path) const
	{
		if (!IsNearSecond(Path[0])) { return false; }
		for (int32 Piece = 1; Piece < Path.Num(); ++Piece)
		{
			if (!PieceStaysNearSecond(Path[Piece - 1], Path[Piece])) { return false; }
		}
		return true;
	}

private:
	[[nodiscard]]
	bool PieceStaysNearSecond(const FVector2D& From, const FVector2D& To) const
	{
		const int32 Steps = FMath::Max(1, FMath::CeilToInt32(FVector2D::Distance(From, To) / (0.5 * WeaveDistance)));
		for (int32 Step = 1; Step <= Steps; ++Step)
		{
			const double Alpha = static_cast<double>(Step) / static_cast<double>(Steps);
			if (!IsNearSecond(FMath::Lerp(From, To, Alpha))) { return false; }
		}
		return true;
	}

	[[nodiscard]]
	bool IsNearSecond(const FVector2D& Point) const
	{
		for (int32 Segment = 1; Segment < Second.Num(); ++Segment)
		{
			const FVector2D Closest = FMath::ClosestPointOnSegment2D(Point, Second[Segment - 1], Second[Segment]);
			if (FVector2D::DistSquared(Point, Closest) <= WeaveDistanceSquared) { return true; }
		}
		return false;
	}

	TConstArrayView<FVector2D> Second;
	double WeaveDistance = 0.0;
	double WeaveDistanceSquared = 0.0;
};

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

extern TAutoConsoleVariable<int32> CVarCrossingWeaveDistance;

class FWireReadabilityMeter
{
public:
	FWireReadabilityMeter(
		const FReadabilityLayout& Layout,
		const FReadabilityLimits& Limits,
		FReadabilityWorkBudget& InWorkBudget,
		FReadabilityMetrics& InMetrics
	);

	void Measure(TConstArrayView<FAdapterEdgeRecord> Edges, EWirePaths WireRoutes);

private:
	[[nodiscard]]
	EReadabilityBudget MarkExhausted();
	[[nodiscard]]
	EReadabilityBudget AddWirePaths(TConstArrayView<FAdapterEdgeRecord> Edges, EWirePaths WireRoutes);
	[[nodiscard]]
	EReadabilityBudget AddWirePath(
		const FAdapterEdgeRecord& Edge, const FVector2D& OutputAnchor, const FVector2D& InputAnchor, EWirePaths WireRoutes
	);
	[[nodiscard]]
	static TArray<FVector2D> LogicalPointsOf(
		const FAdapterEdgeRecord& Edge, const FVector2D& OutputAnchor, const FVector2D& InputAnchor, EWirePaths WireRoutes
	);
	[[nodiscard]]
	static double RenderedLengthOf(TConstArrayView<FVector2D> Points);
	void AddLengthMetrics(const FMeasuredWirePath& Path, const FVector2D& OutputAnchor, const FVector2D& InputAnchor);
	void AddExecutionDirectionMetrics(
		const FAdapterEdgeRecord& Edge, double BackwardDistance, const FVector2D& OutputAnchor, const FVector2D& InputAnchor
	);
	void AddPreferredAlignmentMetrics(const FString& Key, const FVector2D& OutputAnchor, const FVector2D& InputAnchor);
	void AddDataDirectionMetrics(const FString& Key, double BackwardDistance);
	[[nodiscard]]
	EReadabilityBudget FindWiresThroughNodes();
	[[nodiscard]]
	EReadabilityBudget FindWireThroughNode(const FMeasuredWirePath& Path, const FAdapterNodeRecord& Node);
	void CountCrossings();
	[[nodiscard]]
	EReadabilityBudget CountCrossing(const FMeasuredWirePath& First, const FMeasuredWirePath& Second);
	[[nodiscard]]
	static bool IsTargetWire(const FMeasuredWirePath& Path);
	[[nodiscard]]
	static bool IsCrossingSkipped(const FMeasuredWirePath& First, const FMeasuredWirePath& Second);
	[[nodiscard]]
	static bool IsSeparated(const FBox2D& First, const FBox2D& Second);
	[[nodiscard]]
	static bool IsSeparatedOrTouching(const FBox2D& First, const FBox2D& Second);
	[[nodiscard]]
	EReadabilityBudget ChargeSegmentPairs(const FMeasuredWirePath& First, const FMeasuredWirePath& Second);
	[[nodiscard]]
	static TArray<FVector2D, TInlineAllocator<2>> SharedTerminals(const FMeasuredWirePath& First, const FMeasuredWirePath& Second);
	[[nodiscard]]
	int32 IntersectionsOf(const FMeasuredWirePath& First, const FMeasuredWirePath& Second) const;
	void RecordCrossing(const FMeasuredWirePath& First, const FMeasuredWirePath& Second, int32 IntersectionCount);

	TConstArrayView<FAdapterNodeRecord> Nodes;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	const double MinimumPreferredExecutionGap;
	const EWireCheckShape WireCheckShape;
	FReadabilityWorkBudget& WorkBudget;
	FReadabilityMetrics& Metrics;
	const int32 CrossingWeaveDistance;
	TArray<FMeasuredWirePath> WirePaths;
};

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

struct FRootPositions
{
	const TMap<UEdGraphNode*, FVector2D>& Original;
	const TMap<UEdGraphNode*, FVector2D>& Candidate;

	[[nodiscard]]
	TOptional<TPair<FVector2D, FVector2D>> Find(UEdGraphNode* Root) const
	{
		const FVector2D* OriginalPosition = Original.Find(Root);
		const FVector2D* CandidatePosition = Candidate.Find(Root);
		if (OriginalPosition == nullptr || CandidatePosition == nullptr) { return {}; }
		return TPair<FVector2D, FVector2D>(*OriginalPosition, *CandidatePosition);
	}
};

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

constexpr int32 MaxWireNodeHitSamples = 6;

class FWireNodeHitReport
{
public:
	FWireNodeHitReport(const TMap<UEdGraphNode*, int32>& InExecutionRanks, const TMap<const UEdGraphNode*, int32>& InComponents)
		: ExecutionRanks(InExecutionRanks)
		, Components(InComponents)
	{
	}

	void Add(const FPhysicalWireNodeHit& Hit)
	{
		++NewHits;
		const FString Category = HitCategory(Hit);
		++Categories.FindOrAdd(Category);
		if (Samples.Num() < MaxWireNodeHitSamples) { Samples.Add(HitSample(Hit, Category)); }
	}

	[[nodiscard]]
	FString Describe() const
	{
		if (NewHits == 0) { return FString(); }
		return FString::Printf(
			TEXT("Wire-under-node analysis: %d new pair(s): %s; samples %s"),
			NewHits,
			*FString::Join(CategoryCounts(), TEXT(", ")),
			*FString::Join(Samples, TEXT(" "))
		);
	}

private:
	[[nodiscard]]
	int32 RankOf(const UEdGraphNode* Node) const
	{
		const int32* Rank = ExecutionRanks.Find(const_cast<UEdGraphNode*>(Node));
		return Rank != nullptr ? *Rank : INDEX_NONE;
	}

	[[nodiscard]]
	int32 ComponentOf(const UEdGraphNode* Node) const
	{
		const int32* Component = Components.Find(Node);
		return Component != nullptr ? *Component : INDEX_NONE;
	}

	[[nodiscard]]
	const TCHAR* HitShape(const FPhysicalWireNodeHit& Hit) const
	{
		const int32 SourceRank = RankOf(Hit.OutputNode);
		const int32 TargetRank = RankOf(Hit.InputNode);
		if (ComponentOf(Hit.OutputNode) != ComponentOf(Hit.InputNode)) { return TEXT("cross-subsection"); }
		if (Hit.InputAnchor.X <= Hit.OutputAnchor.X) { return TEXT("backward"); }
		if (SourceRank == INDEX_NONE) { return TEXT("from-provider"); }
		if (TargetRank != INDEX_NONE && TargetRank - SourceRank > 1) { return TEXT("long"); }
		return TEXT("adjacent");
	}

	[[nodiscard]]
	static bool IsObstacleBetweenAnchors(const FPhysicalWireNodeHit& Hit)
	{
		return Hit.ObstacleBounds.Min.X >= FMath::Min(Hit.OutputAnchor.X, Hit.InputAnchor.X)
			&& Hit.ObstacleBounds.Max.X <= FMath::Max(Hit.OutputAnchor.X, Hit.InputAnchor.X);
	}

	[[nodiscard]]
	FString HitCategory(const FPhysicalWireNodeHit& Hit) const
	{
		return FString::Printf(
			TEXT("%s %s%s under %s%s"),
			Hit.bExecution ? TEXT("exec") : TEXT("data"),
			HitShape(Hit),
			Hit.bRerouted ? TEXT(" rerouted") : TEXT(""),
			RankOf(Hit.Obstacle) == INDEX_NONE ? TEXT("provider") : TEXT("exec node"),
			IsObstacleBetweenAnchors(Hit) ? TEXT("") : TEXT(" outside span")
		);
	}

	[[nodiscard]]
	FString HitSample(const FPhysicalWireNodeHit& Hit, const FString& Category) const
	{
		return FString::Printf(
			TEXT("[%s: ranks %d->%d over %d, dx %.0f dy %.0f, obstacle %s at (%.0f,%.0f)-(%.0f,%.0f)]"),
			*Category,
			RankOf(Hit.OutputNode),
			RankOf(Hit.InputNode),
			RankOf(Hit.Obstacle),
			Hit.InputAnchor.X - Hit.OutputAnchor.X,
			Hit.InputAnchor.Y - Hit.OutputAnchor.Y,
			*Hit.Obstacle->GetName(),
			Hit.ObstacleBounds.Min.X,
			Hit.ObstacleBounds.Min.Y,
			Hit.ObstacleBounds.Max.X,
			Hit.ObstacleBounds.Max.Y
		);
	}

	[[nodiscard]]
	TArray<FString> CategoryCounts() const
	{
		TMap<FString, int32> Sorted = Categories;
		Sorted.ValueSort([](const int32 A, const int32 B) { return A > B; });
		TArray<FString> CategoryText;
		for (const TPair<FString, int32>& Category : Sorted)
		{
			CategoryText.Add(FString::Printf(TEXT("%d %s"), Category.Value, *Category.Key));
		}
		return CategoryText;
	}

	const TMap<UEdGraphNode*, int32>& ExecutionRanks;
	const TMap<const UEdGraphNode*, int32>& Components;
	TMap<FString, int32> Categories;
	TArray<FString> Samples;
	int32 NewHits = 0;
};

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

TAutoConsoleVariable<int32> CVarLoopNodesOwnColumns(
	TEXT("GraphFormatter.Experiment.LoopNodesOwnColumns"),
	0,
	TEXT("Reflow: the nodes of an execution loop (wires that lead back to an earlier node) each take their own column ")
		TEXT("in exec order from the loop's entry, so only the wire that closes the loop points backward. 0 (default): the ")
			TEXT("loop's nodes share one column.")
);

TAutoConsoleVariable<int32> CVarBranchPathPullsTowardMainLine(
	TEXT("GraphFormatter.Experiment.BranchPathPullsTowardMainLine"),
	0,
	TEXT("Reflow: a branch path may also move up toward the main line until it is BranchPathGapCells clear of the ")
		TEXT("nodes in its columns. 0 (default): branch paths only move down, away from the main line.")
);

TAutoConsoleVariable<int32> CVarLaneReservesRerouteSpanOnly(
	TEXT("GraphFormatter.Experiment.LaneReservesRerouteSpanOnly"),
	0,
	TEXT("Routing: a new lane reserves its row only between its first and last reroute, not from pin to pin, so another ")
		TEXT("lane can reuse the rest of the row. The other lane stays one cell away, the paths may not cross, and neither ")
			TEXT("passes within half a reroute of the other. 0 (default): the row is reserved from pin to pin.")
);

TAutoConsoleVariable<int32> CVarAllowExecOutputReroutes(
	TEXT("GraphFormatter.Experiment.AllowExecOutputReroutes"),
	0,
	TEXT("Routing: add reroutes to an exec wire whose output pin has only that one link. 0 (default): such routes are ")
		TEXT("refused, because the Blueprint schema would break the output's other links when the reroute connects.")
);

enum class ESkipFarSegmentPairs : uint8
{
	Off,
	On,
	RetryBackwardOrUnderNode,
	RetryBackward,
};

constexpr FGraphNamedChoice SkipFarSegmentPairsChoices[] = {
	{ TEXT("Off"),					  static_cast<int32>(ESkipFarSegmentPairs::Off)                      },
	{ TEXT("On"),					   static_cast<int32>(ESkipFarSegmentPairs::On)                       },
	{ TEXT("RetryBackwardOrUnderNode"), static_cast<int32>(ESkipFarSegmentPairs::RetryBackwardOrUnderNode) },
	{ TEXT("RetryBackward"),            static_cast<int32>(ESkipFarSegmentPairs::RetryBackward)            },
};
TAutoConsoleVariable<FString> CVarSkipFarSegmentPairs(
	TEXT("GraphFormatter.Experiment.SkipFarSegmentPairs"),
	TEXT("Off"),
	TEXT("Routing: segment pairs whose boxes are too far apart to touch are skipped without charging the routing work ")
		TEXT("budget. On: always; results of every test are unchanged. RetryBackwardOrUnderNode: only a wire that ran ")
			TEXT("out of budget is planned again this way, and keeps the new result only when its direct wire runs backward ")
				TEXT("or passes under a node. RetryBackward: as RetryBackwardOrUnderNode, for backward wires only. Off ")
					TEXT("(default): every pair is charged. Numbers 0-3 also work.")
);

enum class EStrictWireUnderNodeTest : uint8
{
	Off,
	On,
	OnAndTryNearWires,
};

constexpr FGraphNamedChoice StrictWireUnderNodeTestChoices[] = {
	{ TEXT("Off"),               static_cast<int32>(EStrictWireUnderNodeTest::Off)               },
	{ TEXT("On"),                static_cast<int32>(EStrictWireUnderNodeTest::On)                },
	{ TEXT("OnAndTryNearWires"), static_cast<int32>(EStrictWireUnderNodeTest::OnAndTryNearWires) },
};
TAutoConsoleVariable<FString> CVarStrictWireUnderNodeTest(
	TEXT("GraphFormatter.Experiment.StrictWireUnderNodeTest"),
	TEXT("Off"),
	TEXT("Routing: On: a direct wire counts as passing under a node only when its drawn path enters a node box other ")
		TEXT("than its two ends, as the scorecard counts it. OnAndTryNearWires: as On, and a wire that only comes near a ")
			TEXT("node still tries routes, keeping one only when it removes a crossing and adds none. Off (default): node ")
				TEXT("boxes grow by the obstacle clearance, and half of each end node counts. Numbers 0-2 also work.")
);

TAutoConsoleVariable<int32> CVarNearMissLaneOnlyIfSiblingUnderNode(
	TEXT("GraphFormatter.Experiment.NearMissLaneOnlyIfSiblingUnderNode"),
	0,
	TEXT("WireModel = Straight only, with NearMissWireTakesLane = false: a wire that comes near a node takes a lane ")
		TEXT("only when another wire from the same output pin passes under a node. 0 (default): off.")
);

constexpr FGraphNamedChoice RoutesAvoidOtherBranchPathsChoices[] = {
	{ TEXT("Off"),                 static_cast<int32>(ERoutesAvoidOtherBranchPaths::Off)                 },
	{ TEXT("On"),				  static_cast<int32>(ERoutesAvoidOtherBranchPaths::On)                  },
	{ TEXT("OnWithCellClearance"), static_cast<int32>(ERoutesAvoidOtherBranchPaths::OnWithCellClearance) },
};
TAutoConsoleVariable<FString> CVarRoutesAvoidOtherBranchPaths(
	TEXT("GraphFormatter.Experiment.RoutesAvoidOtherBranchPaths"),
	TEXT("Off"),
	TEXT("Routing: a new route may not pass through the rows of a branch path that holds neither end of its wire, and ")
		TEXT("lanes just outside the ends' own branch path are tried first. On: those lanes keep the obstacle clearance. ")
			TEXT("OnWithCellClearance: they need one cell. Off (default). Numbers 0-2 also work.")
);

[[nodiscard]]
ERoutesAvoidOtherBranchPaths ReadRoutesAvoidOtherBranchPaths()
{
	return static_cast<ERoutesAvoidOtherBranchPaths>(
		ReadChoiceSwitch(CVarRoutesAvoidOtherBranchPaths, RoutesAvoidOtherBranchPathsChoices, 0)
	);
}

TAutoConsoleVariable<int32> CVarLaneTakesFirstFreeRow(
	TEXT("GraphFormatter.Experiment.LaneTakesFirstFreeRow"),
	0,
	TEXT("Routing: a route lane moves out to the first row whose span is free of other routes' horizontal runs, and runs that share a row or column are found from those runs instead of by comparing every pair of segments. 0 (default): pair scoring.")
);

TAutoConsoleVariable<int32> CVarKeepAuthoredEventOrder(
	TEXT("GraphFormatter.Experiment.KeepAuthoredEventOrder"),
	0,
	TEXT("Reflow: events and functions in the same EntryOrder band keep the user's top-to-bottom order. 0 (default): ")
		TEXT("they sort by name, so the user's positions never decide the order.")
);
TAutoConsoleVariable<int32> CVarSharedTargetMajoritySide(
	TEXT("GraphFormatter.Experiment.SharedTargetMajoritySide"),
	0,
	TEXT("Reflow: a node that several exec outputs of one Branch or Sequence lead to sits on the side of the main line ")
		TEXT("where most of those outputs are; a tie keeps its first output's side. 0 (default): its first output's side.")
);

TAutoConsoleVariable<int32> CVarRouteThroughGapsBetweenGroups(
	TEXT("GraphFormatter.Experiment.RouteThroughGapsBetweenGroups"),
	0,
	TEXT("Routing: a wire between two event groups may leave along a free row beside its own group, cross the groups ")
		TEXT("between in a vertical gap clear of their nodes, and enter along a free row beside the other group. 0 ")
			TEXT("(default): it climbs only beside its pins.")
);

TAutoConsoleVariable<int32> CVarRerouteDropClearsEndNode(
	TEXT("GraphFormatter.Experiment.RerouteDropClearsEndNode"),
	0,
	TEXT("Routing: the vertical piece of a route beside an end pin moves out along the grid until its reroute clears ")
		TEXT("that node. 0 (default): it sits one routing channel from the pin, so on a grid-aligned node the reroute ")
			TEXT("overlaps the node and the route is refused.")
);

constexpr FGraphNamedChoice OrderGroupsByDataFlowChoices[] = {
	{ TEXT("Off"),				   static_cast<int32>(K2Layout::EOrderGroupsByDataFlow::Off)                   },
	{ TEXT("ProviderAboveReader"),   static_cast<int32>(K2Layout::EOrderGroupsByDataFlow::ProviderAboveReader)   },
	{ TEXT("ReadersFollowProvider"), static_cast<int32>(K2Layout::EOrderGroupsByDataFlow::ReadersFollowProvider) },
};
TAutoConsoleVariable<FString> CVarOrderGroupsByDataFlow(
	TEXT("GraphFormatter.Experiment.OrderGroupsByDataFlow"),
	TEXT("Off"),
	TEXT("Reflow: within an EntryOrder band, an event group that reads a value from another group comes below it. ")
		TEXT("ProviderAboveReader: the group that provides the value moves up to just above its first reader. ")
			TEXT("ReadersFollowProvider: also, readers follow right after their provider. Off (default): band, then name. ")
				TEXT("Numbers 0-2 also work.")
);

TAutoConsoleVariable<int32> CVarAuthoredReroutesTryStraight(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesTryStraight"),
	0,
	TEXT("Reflow: a user's chain of data reroutes first tries a run on its reader's pin row (reroutes evenly spread when ")
		TEXT("the pins share a row, else grouped before the reader) and takes it when no reroute sits on a node and the ")
			TEXT("drawn wire passes under none. 0 (default): always a lane below its ends.")
);

TAutoConsoleVariable<int32> CVarAuthoredReroutesBetweenPinRows(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesBetweenPinRows"),
	0,
	TEXT("Reflow: a user's reroute net (reroutes joined to each other) whose pins sit on several rows first tries a ")
		TEXT("free grid row between its top and bottom pin rows, half a cell clear of the nodes it passes. 0 (default): ")
			TEXT("only rows below its pins (above for Target values).")
);
TAutoConsoleVariable<int32> CVarAuthoredReroutesTryOtherSide(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesTryOtherSide"),
	0,
	TEXT("Reflow: a user's reroute net whose lanes on its usual side (below; above for Target values) all leave wires ")
		TEXT("under nodes also tries the other side, and takes it only with fewer such wires. 0 (default): usual side only.")
);

TAutoConsoleVariable<int32> CVarSharedInputUnderBranchNode(
	TEXT("GraphFormatter.Experiment.SharedInputUnderBranchNode"),
	0,
	TEXT("Reflow: an input read on two or more branch paths of one Branch or Sequence, and not on that node's own path, ")
		TEXT("stacks under that node instead of its first reader, so its wires run forward into every path. 0 (default): ")
			TEXT("it stacks under its first reader.")
);

TAutoConsoleVariable<int32> CVarAuthoredReroutesMayGoAbove(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesMayGoAbove"),
	0,
	TEXT("Reflow: a user's chain of data reroutes also tries the lanes above its ends and takes one when it crosses ")
		TEXT("fewer wires, or as many with less travel (GeneratedLanesMayGoAbove = FewerCrossings for user reroutes). 0 ")
			TEXT("(default): below.")
);

TAutoConsoleVariable<int32> CVarAuthoredReroutesAvoidOtherBranchPaths(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesAvoidOtherBranchPaths"),
	0,
	TEXT("Reflow: a user reroute lane whose wire would pass through the rows of a branch path that holds neither of ")
		TEXT("its ends moves to the nearest clear lane that passes through none; else it stays. 0 (default): off.")
);

TAutoConsoleVariable<int32> CVarEndNodeStepsSkipWireRows(
	TEXT("GraphFormatter.Experiment.EndNodeStepsSkipWireRows"),
	0,
	TEXT("Reflow: the .graph-format rule EndNodesOnPinRows is skipped when an end node would sit on another end node's wire row, so no wire ")
		TEXT("passes under an end node. 0 (default): it runs whenever no node box lands on another node.")
);

TAutoConsoleVariable<int32> CVarUnwiredGroupsShareRow(
	TEXT("GraphFormatter.Experiment.UnwiredGroupsShareRow"),
	0,
	TEXT("Reflow: event groups that follow each other and hold only nodes with no wire share one row, left to right. ")
		TEXT("0 (default): each starts its own row band, EventGroupGridCells apart.")
);

constexpr FGraphNamedChoice GeneratedLanesMayGoAboveChoices[] = {
	{ TEXT("Off"),            0 },
	{ TEXT("LessTravel"),     1 },
	{ TEXT("FewerCrossings"), 2 },
};
TAutoConsoleVariable<FString> CVarGeneratedLanesMayGoAbove(
	TEXT("GraphFormatter.Experiment.GeneratedLanesMayGoAbove"),
	TEXT("Off"),
	TEXT("Reflow lanes: a new lane for a wire into a pin other than Target also tries the rows above its ends. ")
		TEXT("LessTravel: the upper row wins when it needs less travel up and down and passes no more wired pins on the ")
			TEXT("wire's two nodes. FewerCrossings: the upper row wins when it crosses fewer wires, or as many with less ")
				TEXT("travel. Off (default): such lanes run below their ends. Numbers 0-2 also work.")
);

TAutoConsoleVariable<int32> CVarPreserveLayoutKeepsCommentEdges(
	TEXT("GraphFormatter.Experiment.PreserveLayoutKeepsCommentEdges"),
	0,
	TEXT("Preserve layout: a comment whose members all belong to one event group moves with the group, and each side ")
		TEXT("is the tighter of the user's edge and the padded edge, grown only as far as its members need. 0 (default): ")
			TEXT("the box is fitted around its members with full comment padding, which can overlap a box drawn close by.")
);

TAutoConsoleVariable<int32> CVarUnreadInputNeedsClearStack(
	TEXT("GraphFormatter.Experiment.UnreadInputNeedsClearStack"),
	0,
	TEXT("Layout: an input node that no placed node reads (an unread value, a loop of data nodes) is placed where ")
		TEXT("its whole stack of inputs is clear of other nodes. 0 (default): only its own box is checked.")
);

TAutoConsoleVariable<int32> CVarRerouteExecMergeInputs(
	TEXT("GraphFormatter.Experiment.RerouteExecMergeInputs"),
	0,
	TEXT("Routing: an exec wire into an input that other wires also reach (a merge) may get reroutes; the other links stay. 0 (default): only inputs with one link are routed.")
);

TAutoConsoleVariable<int32> CVarCrossingWeaveDistance(
	TEXT("GraphFormatter.Experiment.CrossingWeaveDistance"),
	0,
	TEXT("Readability: two drawn wires that cross several times while they stay within this many units of each other (weaving) count only the crossings that change their order. Hits along the first wire form one group while every point of it between two hits lies this near the other wire; a group of k hits counts k mod 2. 0 (default): every crossing counts.")
);

TAutoConsoleVariable<int32> CVarRetryLanesUntilStable(
	TEXT("GraphFormatter.Experiment.RetryLanesUntilStable"),
	0,
	TEXT("Reflow: a wire that found no lane tries again after the other wires took theirs, until a pass adds no lane, ")
		TEXT("as a second format would. 0 (default): one pass.")
);

TAutoConsoleVariable<float> CVarBackwardExecGrowthAllowanceCells(
	TEXT("GraphFormatter.Experiment.BackwardExecGrowthAllowanceCells"),
	0.0f,
	TEXT(
		"A layout step may lengthen wires that already run backward by up to this many layout cells when it adds no "
		"backward wire and removes a gap narrower than one cell. 0 (default): no backward wire may grow."
	)
);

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

struct FAuthoredNodeIndex
{
	TSet<UEdGraphNode*> Nodes;
	TMap<UEdGraphNode*, const FAdapterNodeRecord*> Records;
	TArray<UEdGraphNode*> Roots;
	TArray<double> RootXs;
};

struct FAuthoredMovement
{
	int32 LargeMovementCount = 0;
	double MaximumNormalizedMovement = 0.0;
	const UEdGraphNode* FurthestMovedNode = nullptr;
	bool bLargeMovementsAreForwardWithLocalVerticalDrift = true;
};

enum class ETranslationPass : uint8
{
	NoneAdopted,
	Adopted,
};

enum class EOriginalTangle : uint8
{
	Ordinary,
	Severe,
};

enum class EReadabilityGain : uint8
{
	None,
	Material,
};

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
	const EHorizontalSpacingGrowth SpacingGrowth = EHorizontalSpacingGrowth::Limited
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

struct FReadabilityRules
{
	constexpr FReadabilityRules(
		const int32 InWorkBudget, const double InLayoutCellSize, const ELayoutIntent InIntent, const EWireCheckShape InWireCheckShape
	)
		: WorkBudget(InWorkBudget)
		, LayoutCellSize(InLayoutCellSize)
		, Intent(InIntent)
		, WireCheckShape(InWireCheckShape)
	{
	}

	int32 WorkBudget;
	double LayoutCellSize;
	ELayoutIntent Intent;
	EWireCheckShape WireCheckShape;
};

[[nodiscard]]
FReadabilityLimits LimitsFor(const FReadabilityRules& Rules, const EWirePaths WireRoutes)
{ return { Rules.WorkBudget, Rules.LayoutCellSize, WireRoutes, Rules.WireCheckShape }; }

struct FReadabilityEvaluationContext
{
	TConstArrayView<FAdapterNodeRecord> ReadabilityNodes;
	TConstArrayView<FAdapterNodeRecord> AuthoredNodes;
	TConstArrayView<FAdapterEdgeRecord> Edges;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& OriginalPositions;
	const FReadabilityMetrics& OriginalReadability;
	FReadabilityRules Rules;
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
	const EWirePaths WireRoutes,
	const EHorizontalSpacingGrowth SpacingGrowth = EHorizontalSpacingGrowth::Limited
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

struct FFallbackShapeLimits
{
	TMap<FString, double> MaximumInputWireLengths;
	FVector2D MaximumExtent = FVector2D::ZeroVector;
	double LayoutCellSize = 1.0;
};

constexpr double FallbackInputWireSlackCells = 2.0;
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
	// A rejected trial ran out of work budget, so "no move" does not prove a fixed point.
	bool bTrialBudgetExhausted = false;
};

[[nodiscard]]
EK2FallbackOutcome RejectedFallbackOutcome(const FConservativeFallbackResult& Fallback)
{
	return Fallback.Readability.bWorkBudgetExhausted ? EK2FallbackOutcome::BudgetExhausted : EK2FallbackOutcome::Rejected;
}

struct FAuthoredLaneChain
{
	UEdGraphPin* OutputPin = nullptr;
	UEdGraphPin* InputPin = nullptr;
	TArray<UEdGraphNode*> Knots;
	FString Key;
};

struct FRerouteLane
{
	double Y = 0.0;
	double Left = 0.0;
	double Right = 0.0;
	TArray<FVector2D> Path;
};

struct FLaneClimb
{
	double X = 0.0;
	double Top = 0.0;
	double Bottom = 0.0;
};

enum class ELaneTrace : uint8
{
	Off,
	On,
};

enum class ELaneRow : uint8
{
	Free,
	Taken,
};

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

enum class EPointInBoxes : uint8
{
	Outside,
	Inside,
};

[[nodiscard]]
EPointInBoxes PointInsideAnyBox(const FVector2D Point, const TConstArrayView<FBox2D> Boxes)
{
	const bool bInside = Boxes.ContainsByPredicate([&Point](const FBox2D& Box) { return Box.IsInside(Point); });
	return bInside ? EPointInBoxes::Inside : EPointInBoxes::Outside;
}

struct FKnotNetBand
{
	TSet<const UEdGraphNode*> Members;
	double Top = 0.0;
	double Bottom = 0.0;
	TArray<FBox2D> MemberBoxes;
	TArray<FBox2D> Boxes;
};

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

struct FSliceBox
{
	TArray<int32> Key;
	FBox2D Box{ EForceInit::ForceInit };
};

struct FSliceBoxes
{
	TMap<const UEdGraphNode*, TArray<int32>> Keys;
	TArray<FSliceBox> Slices;
};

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

struct FLaneRequest
{
	FString Key;
	FVector2D Source = FVector2D::ZeroVector;
	FVector2D Target = FVector2D::ZeroVector;
	const UEdGraphNode* SourceNode = nullptr;
	const UEdGraphNode* TargetNode = nullptr;
	const UEdGraphPin* SourcePin = nullptr;
	const UEdGraphPin* TargetPin = nullptr;
	bool bAbove = false;
	int32 KnotCount = 0;
	TOptional<FVector2D> Rows;
	TArray<FBox2D> ForeignBoxes;
	TArray<TPair<FBox2D, TArray<FVector2D>>> OtherWires;
	TArray<FBox2D> SliceForeignBoxes;
	const TMap<const UEdGraphNode*, int32>* NodeComponents = nullptr;
	TArray<FBox2D> ForeignComponentBoxes;
	int32 MaxDropCells = 0;
	double RowPitch = 0.0;
	bool bEndAtPreviousExit = false;
	bool bClearUnderReroutesOnly = false;
	bool bUpFromSource = false;
	TOptional<double> PreferredRow;
	bool bCornerAtReader = false;
	bool bCornerInGutters = false;
	TConstArrayView<FLaneClimb> Climbs;
	ELaneTrace Trace = ELaneTrace::Off;
};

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

static_assert(CrossProductMargin == ReadabilityEpsilon);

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

enum class ELaneOtherSide : uint8
{
	Off,
	LessTravel,
	FewerCrossings,
};

struct FLanePlanOptions
{
	double Cell = 0.0;
	double Microgrid = 0.0;
	ELaneEdges LaneEdges = ELaneEdges::Ordinary;
	int32 MaxKnots = 0;
	EUnclearLane UnclearLane = EUnclearLane::Reject;
	ELaneOtherSide OtherSide = ELaneOtherSide::Off;
	EWireCheckShape WireCheckShape = EWireCheckShape::Spline;
};

struct FLanePlan
{
	TArray<FVector2D> Centres;
	ELaneClearance Clearance = ELaneClearance::Blocked;
	TOptional<FLaneClimb> Climb;
	TArray<FString> Trace;
};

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

class FRerouteLanePlanner
{
public:
	FRerouteLanePlanner(
		const FLaneRequest& InRequest,
		const TMap<UEdGraphNode*, FBox2D>& InObstacles,
		TArray<FRerouteLane>& InLanes,
		const FLanePlanOptions& InOptions
	);
	FRerouteLanePlanner(const FRerouteLanePlanner&) = delete;
	FRerouteLanePlanner& operator=(const FRerouteLanePlanner&) = delete;

	[[nodiscard]]
	FLanePlan Plan();

private:
	static constexpr int32 MaximumLaneSteps = 256;
	static constexpr int32 LanesTried = 4;
	static constexpr int32 ContainedRows = 32;
	static constexpr int32 BaseColumnSteps = 4;
	static constexpr int32 GuttersPerRow = 3;
	static constexpr int32 TracedCornerRefusals = 4;
	static constexpr int32 TracedBlockedRoutes = 6;

	enum class ERowFreedom : uint8
	{
		Taken,
		Free,
	};

	enum class ESidePick : uint8
	{
		Requested,
		Other,
	};

	enum class EPreferredRow : uint8
	{
		NotFound,
		Found,
	};

	enum class ELaneDistance : uint8
	{
		Within,
		Beyond,
	};

	struct FLaneChoice
	{
		TArray<FVector2D> Chosen;
		TArray<FVector2D> FirstFree;
	};

	struct FSideFrame
	{
		double Step = 0.0;
		double StartY = 0.0;
		int32 RowSteps = 0;
		int32 FreeLanesTried = 0;
	};

	struct FSideSearch
	{
		TArray<FVector2D> Chosen;
		TArray<FVector2D> FirstFree;
		int32 FreeLanes = 0;
		int32 RowsTried = 0;
		int32 CornersRefused = 0;
		int32 RoutesNotClear = 0;
		FString FreeRows;
		TArray<FString> Trace;
	};

	struct FCornerAttempt
	{
		TArray<FVector2D> Centres;
		FString Refusal;
	};

	struct FRunProbe
	{
		double Y = 0.0;
		double Reach = 0.0;
		FVector2D Span = FVector2D::ZeroVector;
		TArray<FVector2D> Path;
		FBox2D OwnRun = FBox2D(EForceInit::ForceInit);
	};

	struct FInsideRowSearch
	{
		FLaneChoice Choice;
		double ClearDistance = TNumericLimits<double>::Max();
		double FreeDistance = TNumericLimits<double>::Max();
	};

	struct FContainedSearch
	{
		TArray<FVector2D> Centres;
		double Travel = TNumericLimits<double>::Max();
	};

	[[nodiscard]]
	TArray<FBox2D> CollectColumnNodes() const;
	[[nodiscard]]
	bool IsColumnNode(const TPair<UEdGraphNode*, FBox2D>& Obstacle) const;
	[[nodiscard]]
	TArray<FString> DescribeColumnNodes() const;

	[[nodiscard]]
	TOptional<TArray<FVector2D>> TryStraightRow() const;
	[[nodiscard]]
	TArray<FVector2D> StraightCentres() const;
	[[nodiscard]]
	FLaneChoice SearchRows();
	[[nodiscard]]
	double PreferredRowY() const;
	[[nodiscard]]
	EPreferredRow TryPreferredRow(FLaneChoice& Choice) const;
	void TracePreferredRow(EPreferredRow Preferred);
	void SearchRequestedSide(FLaneChoice& Choice);
	void SearchWithCorners(FLaneChoice& Choice);
	void ConsiderOtherSide(FLaneChoice& Choice);
	[[nodiscard]]
	bool MayTryOtherSide() const;
	[[nodiscard]]
	ESidePick PickSide(const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other) const;
	void TraceSidePick(const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other, ESidePick Pick);
	void KeepInsideRows(FLaneChoice& Choice) const;
	[[nodiscard]]
	bool LeavesRows(const TArray<FVector2D>& Picked) const;
	[[nodiscard]]
	FLaneChoice FindInsideRows() const;
	void TryInsideRow(double Y, double Distance, FInsideRowSearch& Search) const;
	void KeepOutOfForeignSlices(FLaneChoice& Choice) const;
	void SearchContainedSide(ELaneSide Side, double MaximumTravel, FContainedSearch& Search) const;
	[[nodiscard]]
	TOptional<TArray<FVector2D>> FirstContainedCentres(double Y) const;
	[[nodiscard]]
	FLanePlan Finish(FLaneChoice Choice);
	[[nodiscard]]
	static TOptional<FLaneClimb> ClimbOf(const TArray<FVector2D>& Centres);

	[[nodiscard]]
	FSideSearch SearchSide(ELaneSide Side, ELaneCorner Corner) const;
	[[nodiscard]]
	FSideFrame MakeSideFrame(ELaneSide Side) const;
	[[nodiscard]]
	ELaneDistance DropDistanceAt(double Y) const;
	[[nodiscard]]
	ERowFreedom TryRowColumns(double Y, ELaneCorner Corner, FSideSearch& Search) const;
	void TryRowCandidate(double Y, TArray<FVector2D> Centres, ELaneCorner Corner, FSideSearch& Search) const;
	void TryRowGutters(double Y, FSideSearch& Search) const;
	[[nodiscard]]
	TOptional<double> GutterCornerX(TConstArrayView<FVector2D> Spanned, int32 Index, double LastTriedX) const;
	[[nodiscard]]
	FCornerAttempt TryAddCorner(TArray<FVector2D> Centres) const;
	[[nodiscard]]
	TOptional<FString> CornerOnObstacle(const FVector2D& Corner) const;
	[[nodiscard]]
	bool CornerSharesClimb(const FVector2D& Corner, double LaneY) const;
	void TraceCornerRefusal(double Y, const FString& Refusal, FSideSearch& Search) const;
	void TraceBlockedRoute(double Y, const TArray<FVector2D>& Centres, FSideSearch& Search) const;
	[[nodiscard]]
	FString DescribeBlocker(const TArray<FVector2D>& Centres) const;
	void TraceSide(ELaneSide Side, ELaneCorner Corner, const FSideFrame& Frame, FSideSearch& Search) const;

	[[nodiscard]]
	TArray<FVector2D> ColumnsAt(double Y) const;
	[[nodiscard]]
	TArray<FVector2D> KnotCentres(double LastX, double Y) const;
	[[nodiscard]]
	TArray<double> SpreadKnotXs(double LastX) const;
	[[nodiscard]]
	TArray<double> ColumnKnotXs(double LastX, double Y) const;
	[[nodiscard]]
	TArray<double> ColumnEdgesAt(double Y) const;
	[[nodiscard]]
	TArray<double> SampledColumnEdges(TConstArrayView<FVector2D> Spanned, int32 Room) const;
	[[nodiscard]]
	double LastXAt(double Y, int32 Step) const;
	[[nodiscard]]
	int32 RowsFor(int32 Cells) const;
	[[nodiscard]]
	ELaneSide RequestedSide() const;

	[[nodiscard]]
	FVector2D SpanOf(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	TArray<FVector2D> LogicalPath(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	TArray<FVector2D> CheckedPath(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	ELaneRow PlannedRowAt(double Y, const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool IsKnotRunTaken(double Y, const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool LaneBlocksRun(const FRerouteLane& Lane, const FRunProbe& Probe) const;
	[[nodiscard]]
	bool LaneIsFree(double Y, const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	FVector2D NodeSpanFor(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool RouteIsClear(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool EntersForeignSlice(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool KnotOnObstacle(const FVector2D& Centre) const;
	[[nodiscard]]
	bool AnyKnotOnObstacle(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool AnyKnotInForeignBox(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool AnyKnotOnObstacleOrForeignBox(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	double TravelAt(double Y) const;
	[[nodiscard]]
	double Travel(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	int32 Crossings(const TArray<FVector2D>& Centres) const;
	void AddLane(const TArray<FVector2D>& Centres);

	const FLaneRequest& Request;
	const TMap<UEdGraphNode*, FBox2D>& Obstacles;
	TArray<FRerouteLane>& Lanes;
	const FLanePlanOptions Options;
	const double Cell;
	const double Microgrid;
	const FVector2D KnotHalf;
	const FVector2D Source;
	const FVector2D Target;
	const double FirstFreeX;
	const bool bKnotRun;
	const double RowPitch;
	const int32 ExitSteps;
	const int32 ColumnSteps;
	const bool bUpFromSource;
	const TArray<FBox2D> ColumnNodes;
	TArray<FString> Trace;
};

FRerouteLanePlanner::FRerouteLanePlanner(
	const FLaneRequest& InRequest,
	const TMap<UEdGraphNode*, FBox2D>& InObstacles,
	TArray<FRerouteLane>& InLanes,
	const FLanePlanOptions& InOptions
)
	: Request(InRequest)
	, Obstacles(InObstacles)
	, Lanes(InLanes)
	, Options(InOptions)
	, Cell(InOptions.Cell)
	, Microgrid(InOptions.Microgrid)
	, KnotHalf(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5)
	, Source(InRequest.Source)
	, Target(InRequest.Target)
	, FirstFreeX(
		  FMath::CeilToDouble((InRequest.Source.X + RerouteKnotWidth * 0.5 + InOptions.Microgrid) / InOptions.Microgrid)
		  * InOptions.Microgrid
	  )
	, bKnotRun(CVarLaneReservesRerouteSpanOnly.GetValueOnAnyThread() != 0)
	, RowPitch(InRequest.RowPitch > 0.0 ? InRequest.RowPitch : InOptions.Cell)
	, ExitSteps(InRequest.bEndAtPreviousExit && InRequest.KnotCount == 0 ? 1 : 0)
	, ColumnSteps(BaseColumnSteps + ExitSteps)
	, bUpFromSource(InRequest.bUpFromSource && !InRequest.bAbove)
	, ColumnNodes(CollectColumnNodes())
{
}

FLanePlan FRerouteLanePlanner::Plan()
{
	Trace = DescribeColumnNodes();
	TOptional<TArray<FVector2D>> Straight = TryStraightRow();
	if (Straight.IsSet())
	{
		AddLane(Straight.GetValue());
		return FLanePlan{ MoveTemp(Straight.GetValue()), ELaneClearance::Clear, {}, MoveTemp(Trace) };
	}
	FLaneChoice Choice = SearchRows();
	KeepInsideRows(Choice);
	KeepOutOfForeignSlices(Choice);
	return Finish(MoveTemp(Choice));
}

TArray<FBox2D> FRerouteLanePlanner::CollectColumnNodes() const
{
	TArray<FBox2D> Nodes;
	if (Request.KnotCount != 0) { return Nodes; }
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (!IsColumnNode(Obstacle)) { continue; }
		const FBox2D& Box = Obstacle.Value;
		Nodes.Add(FBox2D(
			FVector2D(FMath::Max(Box.Min.X, FirstFreeX), Box.Min.Y), FVector2D(FMath::Min(Box.Max.X, Target.X), Box.Max.Y)
		));
	}
	Nodes.Sort([](const FBox2D& A, const FBox2D& B) { return A.Min.X < B.Min.X; });
	return Nodes;
}

bool FRerouteLanePlanner::IsColumnNode(const TPair<UEdGraphNode*, FBox2D>& Obstacle) const
{
	if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { return false; }
	const FBox2D& Box = Obstacle.Value;
	if (Box.Max.X <= Source.X || Box.Min.X >= Target.X || Box.Min.X < Source.X) { return false; }
	const TMap<const UEdGraphNode*, int32>* Components = Request.NodeComponents;
	const int32* SourceComponent = Components != nullptr ? Components->Find(Request.SourceNode) : nullptr;
	if (SourceComponent == nullptr) { return true; }
	const int32* TargetComponent = Components->Find(Request.TargetNode);
	const int32* Component = Components->Find(Obstacle.Key);
	const bool bForeign = Component != nullptr && *Component != *SourceComponent
					   && (TargetComponent == nullptr || *Component != *TargetComponent);
	return !bForeign;
}

TArray<FString> FRerouteLanePlanner::DescribeColumnNodes() const
{
	TArray<FString> Lines;
	if (Request.Trace == ELaneTrace::Off || Request.KnotCount != 0) { return Lines; }
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (!IsColumnNode(Obstacle)) { continue; }
		const FBox2D& Box = Obstacle.Value;
		Lines.Add(
			FString::Printf(
				TEXT("Trace lane column: %s x %.0f..%.0f y %.0f..%.0f"),
				*Obstacle.Key->GetName(),
				Box.Min.X,
				Box.Max.X,
				Box.Min.Y,
				Box.Max.Y
			)
		);
	}
	return Lines;
}

TOptional<TArray<FVector2D>> FRerouteLanePlanner::TryStraightRow() const
{
	if (Request.KnotCount <= 0 || CVarAuthoredReroutesTryStraight.GetValueOnAnyThread() == 0) { return {}; }
	TArray<FVector2D> Straight = StraightCentres();
	const bool bFits = !Straight.IsEmpty() && Straight[0].X - KnotHalf.X >= Source.X + Microgrid;
	if (!bFits || DropDistanceAt(Straight[0].Y) == ELaneDistance::Beyond) { return {}; }
	if (PlannedRowAt(Straight[0].Y, Straight) == ELaneRow::Taken || AnyKnotOnObstacleOrForeignBox(Straight))
	{
		return {};
	}
	if (!RouteIsClear(Straight) || EntersForeignSlice(Straight)) { return {}; }
	return Straight;
}

TArray<FVector2D> FRerouteLanePlanner::StraightCentres() const
{
	const double LastX = FMath::FloorToDouble((Target.X - KnotHalf.X - Microgrid) / Microgrid) * Microgrid;
	if (FMath::Abs(Source.Y - Target.Y) <= ReadabilityEpsilon) { return KnotCentres(LastX, Target.Y); }
	const double Pitch = FMath::CeilToDouble((RerouteKnotWidth + Microgrid) / Microgrid) * Microgrid;
	TArray<FVector2D> Straight;
	for (int32 Index = Request.KnotCount - 1; Index >= 0; --Index)
	{
		Straight.Add(FVector2D(LastX - Pitch * static_cast<double>(Index), Target.Y));
	}
	return Straight;
}

FRerouteLanePlanner::FLaneChoice FRerouteLanePlanner::SearchRows()
{
	FLaneChoice Choice;
	const EPreferredRow Preferred = TryPreferredRow(Choice);
	TracePreferredRow(Preferred);
	if (Preferred == EPreferredRow::Found) { return Choice; }
	SearchRequestedSide(Choice);
	SearchWithCorners(Choice);
	ConsiderOtherSide(Choice);
	return Choice;
}

double FRerouteLanePlanner::PreferredRowY() const
{ return FMath::RoundToDouble(Request.PreferredRow.GetValue() / Microgrid) * Microgrid; }

FRerouteLanePlanner::EPreferredRow FRerouteLanePlanner::TryPreferredRow(FLaneChoice& Choice) const
{
	if (!Request.PreferredRow.IsSet() || Request.KnotCount != 0) { return EPreferredRow::NotFound; }
	const double Y = PreferredRowY();
	if (DropDistanceAt(Y) == ELaneDistance::Beyond) { return EPreferredRow::NotFound; }
	for (int32 Column = 0; Column < ColumnSteps; ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (!LaneIsFree(Y, Centres) || !RouteIsClear(Centres)) { continue; }
		Choice.Chosen = MoveTemp(Centres);
		return EPreferredRow::Found;
	}
	return EPreferredRow::NotFound;
}

void FRerouteLanePlanner::TracePreferredRow(const EPreferredRow Preferred)
{
	if (Request.Trace == ELaneTrace::Off || !Request.PreferredRow.IsSet() || Request.KnotCount != 0) { return; }
	const double Y = PreferredRowY();
	const TCHAR* Outcome = Preferred == EPreferredRow::Found          ? TEXT("taken")
						 : DropDistanceAt(Y) == ELaneDistance::Beyond ? TEXT("beyond the lane distance")
																	  : TEXT("not clear");
	Trace.Add(FString::Printf(TEXT("Trace lane preferred row: %.0f %s"), Y, Outcome));
}

void FRerouteLanePlanner::SearchRequestedSide(FLaneChoice& Choice)
{
	FSideSearch Requested = SearchSide(RequestedSide(), ELaneCorner::Without);
	Trace.Append(MoveTemp(Requested.Trace));
	Choice.Chosen = MoveTemp(Requested.Chosen);
	Choice.FirstFree = MoveTemp(Requested.FirstFree);
	if (!bUpFromSource || !Choice.Chosen.IsEmpty()) { return; }
	FSideSearch Below = SearchSide(ELaneSide::Below, ELaneCorner::Without);
	Trace.Append(MoveTemp(Below.Trace));
	Choice.Chosen = MoveTemp(Below.Chosen);
	if (Choice.FirstFree.IsEmpty()) { Choice.FirstFree = MoveTemp(Below.FirstFree); }
}

void FRerouteLanePlanner::SearchWithCorners(FLaneChoice& Choice)
{
	if (!Choice.Chosen.IsEmpty() || !Request.bCornerAtReader || Request.KnotCount != 0) { return; }
	FSideSearch Cornered = SearchSide(RequestedSide(), ELaneCorner::With);
	Trace.Append(MoveTemp(Cornered.Trace));
	Choice.Chosen = MoveTemp(Cornered.Chosen);
	if (!bUpFromSource || !Choice.Chosen.IsEmpty()) { return; }
	FSideSearch CorneredBelow = SearchSide(ELaneSide::Below, ELaneCorner::With);
	Trace.Append(MoveTemp(CorneredBelow.Trace));
	Choice.Chosen = MoveTemp(CorneredBelow.Chosen);
}

void FRerouteLanePlanner::ConsiderOtherSide(FLaneChoice& Choice)
{
	if (!MayTryOtherSide()) { return; }
	FSideSearch Other = SearchSide(ELaneSide::Above, ELaneCorner::Without);
	Trace.Append(MoveTemp(Other.Trace));
	const ESidePick Pick = PickSide(Choice.Chosen, Other.Chosen);
	TraceSidePick(Choice.Chosen, Other.Chosen, Pick);
	if (Pick == ESidePick::Other) { Choice.Chosen = MoveTemp(Other.Chosen); }
}

bool FRerouteLanePlanner::MayTryOtherSide() const
{
	return Options.OtherSide != ELaneOtherSide::Off && !Request.bAbove && !bUpFromSource
		&& (Request.KnotCount == 0 || Options.OtherSide == ELaneOtherSide::FewerCrossings);
}

FRerouteLanePlanner::ESidePick FRerouteLanePlanner::PickSide(const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other) const
{
	if (Other.IsEmpty()) { return ESidePick::Requested; }
	if (Requested.IsEmpty()) { return ESidePick::Other; }
	if (Options.OtherSide == ELaneOtherSide::LessTravel)
	{
		const int32 PassedAbove = CountWiredPinsPassed(Request.SourcePin, ELaneSide::Above)
								+ CountWiredPinsPassed(Request.TargetPin, ELaneSide::Above);
		const int32 PassedBelow = CountWiredPinsPassed(Request.SourcePin, ELaneSide::Below)
								+ CountWiredPinsPassed(Request.TargetPin, ELaneSide::Below);
		const bool bTakeOther = PassedAbove <= PassedBelow && Travel(Other) < Travel(Requested);
		return bTakeOther ? ESidePick::Other : ESidePick::Requested;
	}
	const int32 Above = Crossings(Other);
	const int32 Below = Crossings(Requested);
	const bool bTakeOther = Above < Below || (Above == Below && Travel(Other) < Travel(Requested));
	return bTakeOther ? ESidePick::Other : ESidePick::Requested;
}

void FRerouteLanePlanner::TraceSidePick(const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other, const ESidePick Pick)
{
	if (Request.Trace == ELaneTrace::Off) { return; }
	const auto Describe = [this](const TArray<FVector2D>& Centres)
	{
		if (Centres.IsEmpty()) { return FString(TEXT("none")); }
		return FString::Printf(TEXT("row %.0f crossings %d travel %.0f"), Centres[0].Y, Crossings(Centres), Travel(Centres));
	};
	Trace.Add(
		FString::Printf(
			TEXT("Trace lane side: below %s; above %s; took %s"),
			*Describe(Requested),
			*Describe(Other),
			Pick == ESidePick::Other ? TEXT("above") : TEXT("below")
		)
	);
}

void FRerouteLanePlanner::KeepInsideRows(FLaneChoice& Choice) const
{
	const TArray<FVector2D>& Picked = !Choice.Chosen.IsEmpty() ? Choice.Chosen : Choice.FirstFree;
	if (!Request.Rows.IsSet() || !LeavesRows(Picked)) { return; }
	FLaneChoice Inside = FindInsideRows();
	if (Inside.Chosen.IsEmpty() && Inside.FirstFree.IsEmpty()) { return; }
	Choice = MoveTemp(Inside);
}

bool FRerouteLanePlanner::LeavesRows(const TArray<FVector2D>& Picked) const
{
	return Picked.IsEmpty() || Picked[0].Y < Request.Rows->X || Picked[0].Y > Request.Rows->Y
		|| AnyKnotInForeignBox(Picked);
}

FRerouteLanePlanner::FLaneChoice FRerouteLanePlanner::FindInsideRows() const
{
	const double Middle = 0.5 * (Source.Y + Target.Y);
	FInsideRowSearch Search;
	const double FirstY = FMath::CeilToDouble(Request.Rows->X / RowPitch) * RowPitch;
	const double LastY = Request.Rows->Y + ReadabilityEpsilon;
	for (int32 RowIndex = 0; SteppedRow(FirstY, RowPitch, RowIndex) <= LastY; ++RowIndex)
	{
		const double Y = SteppedRow(FirstY, RowPitch, RowIndex);
		if (DropDistanceAt(Y) == ELaneDistance::Beyond) { continue; }
		TryInsideRow(Y, FMath::Abs(Y - Middle), Search);
	}
	return MoveTemp(Search.Choice);
}

void FRerouteLanePlanner::TryInsideRow(const double Y, const double Distance, FInsideRowSearch& Search) const
{
	for (int32 Column = 0; Column < ColumnSteps; ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (PlannedRowAt(Y, Centres) == ELaneRow::Taken || AnyKnotOnObstacle(Centres) || AnyKnotInForeignBox(Centres))
		{
			continue;
		}
		if (Distance < Search.FreeDistance)
		{
			Search.FreeDistance = Distance;
			Search.Choice.FirstFree = Centres;
		}
		if (Distance < Search.ClearDistance && RouteIsClear(Centres))
		{
			Search.ClearDistance = Distance;
			Search.Choice.Chosen = MoveTemp(Centres);
			return;
		}
	}
}

void FRerouteLanePlanner::KeepOutOfForeignSlices(FLaneChoice& Choice) const
{
	const TArray<FVector2D>& Kept = !Choice.Chosen.IsEmpty() ? Choice.Chosen : Choice.FirstFree;
	if (Kept.IsEmpty() || !EntersForeignSlice(Kept)) { return; }
	const double MaximumTravel = TravelAt(Kept[0].Y) + 2.0 * Cell;
	const ELaneSide NearSide = Request.bAbove ? ELaneSide::Above : ELaneSide::Below;
	const ELaneSide FarSide = Request.bAbove ? ELaneSide::Below : ELaneSide::Above;
	FContainedSearch Search;
	SearchContainedSide(NearSide, MaximumTravel, Search);
	SearchContainedSide(FarSide, MaximumTravel, Search);
	if (!Search.Centres.IsEmpty()) { Choice.Chosen = MoveTemp(Search.Centres); }
}

void FRerouteLanePlanner::SearchContainedSide(const ELaneSide Side, const double MaximumTravel, FContainedSearch& Search) const
{
	const double Step = Side == ELaneSide::Above ? -RowPitch : RowPitch;
	const double StartY = Side == ELaneSide::Above
							? FMath::FloorToDouble(FMath::Min(Source.Y, Target.Y) / RowPitch) * RowPitch
							: FMath::CeilToDouble(FMath::Max(Source.Y, Target.Y) / RowPitch) * RowPitch;
	for (int32 LaneStep = 0; LaneStep < RowsFor(ContainedRows); ++LaneStep)
	{
		const double Y = StartY + Step * LaneStep;
		const double RowTravel = TravelAt(Y);
		if (RowTravel > MaximumTravel || DropDistanceAt(Y) == ELaneDistance::Beyond) { return; }
		if (Request.Rows.IsSet() && (Y < Request.Rows->X || Y > Request.Rows->Y)) { continue; }
		TOptional<TArray<FVector2D>> Centres = FirstContainedCentres(Y);
		if (!Centres.IsSet()) { continue; }
		if (RowTravel < Search.Travel)
		{
			Search.Travel = RowTravel;
			Search.Centres = MoveTemp(Centres.GetValue());
		}
		return;
	}
}

TOptional<TArray<FVector2D>> FRerouteLanePlanner::FirstContainedCentres(const double Y) const
{
	for (int32 Column = 0; Column < ColumnSteps; ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (!LaneIsFree(Y, Centres) || AnyKnotInForeignBox(Centres) || EntersForeignSlice(Centres)
			|| !RouteIsClear(Centres))
		{
			continue;
		}
		return Centres;
	}
	return {};
}

FLanePlan FRerouteLanePlanner::Finish(FLaneChoice Choice)
{
	FLanePlan Result;
	Result.Trace = MoveTemp(Trace);
	Result.Clearance = !Choice.Chosen.IsEmpty() ? ELaneClearance::Clear : ELaneClearance::Blocked;
	if (Choice.Chosen.IsEmpty())
	{
		if (Options.UnclearLane != EUnclearLane::Accept || Choice.FirstFree.IsEmpty()) { return Result; }
		Choice.Chosen = MoveTemp(Choice.FirstFree);
	}
	AddLane(Choice.Chosen);
	Result.Climb = ClimbOf(Choice.Chosen);
	Result.Centres = MoveTemp(Choice.Chosen);
	return Result;
}

TOptional<FLaneClimb> FRerouteLanePlanner::ClimbOf(const TArray<FVector2D>& Centres)
{
	if (!LaneEndsWithCorner(Centres)) { return {}; }
	const double LaneY = Centres[0].Y;
	const double CornerY = Centres.Last().Y;
	return FLaneClimb{ Centres.Last().X, FMath::Min(CornerY, LaneY), FMath::Max(CornerY, LaneY) };
}

FRerouteLanePlanner::FSideSearch FRerouteLanePlanner::SearchSide(const ELaneSide Side, const ELaneCorner Corner) const
{
	const FSideFrame Frame = MakeSideFrame(Side);
	FSideSearch Search;
	for (int32 LaneStep = 0;
		 LaneStep < Frame.RowSteps && Search.FreeLanes < Frame.FreeLanesTried && Search.Chosen.IsEmpty();
		 ++LaneStep)
	{
		const double Y = Frame.StartY + Frame.Step * LaneStep;
		if (Side == ELaneSide::Above && bUpFromSource && Y < Target.Y - ReadabilityEpsilon) { break; }
		if (DropDistanceAt(Y) == ELaneDistance::Beyond) { break; }
		++Search.RowsTried;
		const ERowFreedom Freedom = TryRowColumns(Y, Corner, Search);
		if (Corner == ELaneCorner::With && Request.bCornerInGutters && Search.Chosen.IsEmpty())
		{
			TryRowGutters(Y, Search);
		}
		Search.FreeLanes += Freedom == ERowFreedom::Free ? 1 : 0;
	}
	TraceSide(Side, Corner, Frame, Search);
	return Search;
}

FRerouteLanePlanner::FSideFrame FRerouteLanePlanner::MakeSideFrame(const ELaneSide Side) const
{
	FSideFrame Frame;
	Frame.Step = Side == ELaneSide::Above ? -RowPitch : RowPitch;
	const double AboveFrom = bUpFromSource ? Source.Y : FMath::Min(Source.Y, Target.Y);
	Frame.StartY = Side == ELaneSide::Above ? FMath::FloorToDouble(AboveFrom / RowPitch) * RowPitch
											: FMath::CeilToDouble(FMath::Max(Source.Y, Target.Y) / RowPitch) * RowPitch;
	Frame.RowSteps = Request.MaxDropCells > 0 ? RowsFor(Request.MaxDropCells) + 1 : RowsFor(MaximumLaneSteps);
	Frame.FreeLanesTried = RowsFor(LanesTried);
	return Frame;
}

FRerouteLanePlanner::ELaneDistance FRerouteLanePlanner::DropDistanceAt(const double Y) const
{
	if (Request.MaxDropCells <= 0) { return ELaneDistance::Within; }
	const double Outside = FMath::Max(FMath::Min(Source.Y, Target.Y) - Y, Y - FMath::Max(Source.Y, Target.Y));
	const double Limit = static_cast<double>(Request.MaxDropCells) * Cell + ReadabilityEpsilon;
	return Outside > Limit ? ELaneDistance::Beyond : ELaneDistance::Within;
}

FRerouteLanePlanner::ERowFreedom FRerouteLanePlanner::TryRowColumns(const double Y, const ELaneCorner Corner, FSideSearch& Search) const
{
	ERowFreedom Freedom = ERowFreedom::Taken;
	for (int32 Column = 0; Column < ColumnSteps && Search.Chosen.IsEmpty(); ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (!LaneIsFree(Y, Centres)) { continue; }
		if (Freedom == ERowFreedom::Taken) { Search.FreeRows += FString::Printf(TEXT(" %.0f"), Y); }
		Freedom = ERowFreedom::Free;
		if (Search.FirstFree.IsEmpty()) { Search.FirstFree = Centres; }
		TryRowCandidate(Y, MoveTemp(Centres), Corner, Search);
	}
	return Freedom;
}

void FRerouteLanePlanner::TryRowCandidate(
	const double Y, TArray<FVector2D> Centres, const ELaneCorner Corner, FSideSearch& Search
) const
{
	if (Corner == ELaneCorner::With)
	{
		FCornerAttempt Attempt = TryAddCorner(MoveTemp(Centres));
		if (Attempt.Centres.IsEmpty())
		{
			++Search.CornersRefused;
			TraceCornerRefusal(Y, Attempt.Refusal, Search);
			return;
		}
		Centres = MoveTemp(Attempt.Centres);
	}
	if (RouteIsClear(Centres))
	{
		Search.Chosen = MoveTemp(Centres);
		return;
	}
	++Search.RoutesNotClear;
	TraceBlockedRoute(Y, Centres, Search);
}

void FRerouteLanePlanner::TryRowGutters(const double Y, FSideSearch& Search) const
{
	const TArray<FVector2D> Spanned = ColumnsAt(Y);
	const double LastTriedX = LastXAt(Y, ColumnSteps - 1);
	int32 GuttersTried = 0;
	for (int32 Index = Spanned.Num() - 1; Index >= 0 && GuttersTried < GuttersPerRow && Search.Chosen.IsEmpty(); --Index)
	{
		const TOptional<double> X = GutterCornerX(Spanned, Index, LastTriedX);
		if (!X.IsSet()) { continue; }
		++GuttersTried;
		TArray<FVector2D> Centres = KnotCentres(X.GetValue(), Y);
		if (!LaneIsFree(Y, Centres)) { continue; }
		FCornerAttempt Attempt = TryAddCorner(MoveTemp(Centres));
		if (Attempt.Centres.IsEmpty())
		{
			++Search.CornersRefused;
			continue;
		}
		if (RouteIsClear(Attempt.Centres)) { Search.Chosen = MoveTemp(Attempt.Centres); }
		else
		{
			++Search.RoutesNotClear;
		}
	}
}

TOptional<double> FRerouteLanePlanner::GutterCornerX(
	const TConstArrayView<FVector2D> Spanned, const int32 Index, const double LastTriedX
) const
{
	const double GapLeft = Spanned[Index].Y;
	const double GapRight = Index + 1 < Spanned.Num() ? Spanned[Index + 1].X : Target.X;
	const double X = FMath::FloorToDouble((GapRight - KnotHalf.X - Microgrid) / Microgrid) * Microgrid;
	if (X - KnotHalf.X < GapLeft + Microgrid || X >= LastTriedX) { return {}; }
	return X;
}

FRerouteLanePlanner::FCornerAttempt FRerouteLanePlanner::TryAddCorner(TArray<FVector2D> Centres) const
{
	const FVector2D Corner(Centres.Last().X, Target.Y);
	if (Centres.Num() + 1 > Options.MaxKnots || FMath::Abs(Corner.Y - Centres.Last().Y) < RerouteKnotHeight + Microgrid)
	{
		return FCornerAttempt{ {}, TEXT("knot cap or short rise") };
	}
	TOptional<FString> OnObstacle = CornerOnObstacle(Corner);
	if (OnObstacle.IsSet()) { return FCornerAttempt{ {}, MoveTemp(OnObstacle.GetValue()) }; }
	if (PointInsideAnyBox(Corner, Request.ForeignBoxes) == EPointInBoxes::Inside)
	{
		return FCornerAttempt{ {}, TEXT("corner in a foreign box") };
	}
	if (CornerSharesClimb(Corner, Centres.Last().Y)) { return FCornerAttempt{ {}, TEXT("climb column shared") }; }
	Centres.Add(Corner);
	return FCornerAttempt{ MoveTemp(Centres), FString() };
}

TOptional<FString> FRerouteLanePlanner::CornerOnObstacle(const FVector2D& Corner) const
{
	const FBox2D Knot(Corner - KnotHalf, Corner + KnotHalf);
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (!Obstacle.Value.Intersect(Knot)) { continue; }
		return FString::Printf(
			TEXT("corner (%.0f,%.0f) on %s x %.0f..%.0f"),
			Corner.X,
			Corner.Y,
			*Obstacle.Key->GetName(),
			Obstacle.Value.Min.X,
			Obstacle.Value.Max.X
		);
	}
	return {};
}

bool FRerouteLanePlanner::CornerSharesClimb(const FVector2D& Corner, const double LaneY) const
{
	const double Top = FMath::Min(Corner.Y, LaneY);
	const double Bottom = FMath::Max(Corner.Y, LaneY);
	return Request.Climbs.ContainsByPredicate(
		[&](const FLaneClimb& Climb)
		{
			return FMath::Abs(Climb.X - Corner.X) < RerouteKnotWidth + Microgrid && Climb.Top <= Bottom
				&& Climb.Bottom >= Top;
		}
	);
}

void FRerouteLanePlanner::TraceCornerRefusal(const double Y, const FString& Refusal, FSideSearch& Search) const
{
	if (Request.Trace == ELaneTrace::Off || Search.CornersRefused > TracedCornerRefusals) { return; }
	Search.Trace.Add(FString::Printf(TEXT("Trace lane corner refused: row %.0f, %s"), Y, *Refusal));
}

void FRerouteLanePlanner::TraceBlockedRoute(const double Y, const TArray<FVector2D>& Centres, FSideSearch& Search) const
{
	if (Request.Trace == ELaneTrace::Off || Search.RoutesNotClear > TracedBlockedRoutes) { return; }
	Search.Trace.Add(FString::Printf(TEXT("Trace lane not clear: row %.0f, %s"), Y, *DescribeBlocker(Centres)));
}

FString FRerouteLanePlanner::DescribeBlocker(const TArray<FVector2D>& Centres) const
{
	const TArray<FVector2D> Rendered = CheckedPath(Centres);
	FString Blocker = TEXT("foreign component box");
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { continue; }
		for (int32 Index = 1; Index < Rendered.Num(); ++Index)
		{
			if (!SegmentIntersectsBoxInterior(Rendered[Index - 1], Rendered[Index], Obstacle.Value)) { continue; }
			Blocker = FString::Printf(
				TEXT("%s by leg (%.0f,%.0f)-(%.0f,%.0f)"),
				*Obstacle.Key->GetName(),
				Rendered[Index - 1].X,
				Rendered[Index - 1].Y,
				Rendered[Index].X,
				Rendered[Index].Y
			);
			break;
		}
	}
	return Blocker;
}

void FRerouteLanePlanner::TraceSide(const ELaneSide Side, const ELaneCorner Corner, const FSideFrame& Frame, FSideSearch& Search) const
{
	if (Request.Trace == ELaneTrace::Off) { return; }
	const FString ChosenText = Search.Chosen.IsEmpty() ? FString(TEXT("none"))
													   : FString::Printf(TEXT("row %.0f"), Search.Chosen[0].Y);
	Search.Trace.Add(
		FString::Printf(
			TEXT("Trace lane side %s corner %d: from %.0f, %d of %d rows tried, free rows%s, corners refused %d, routes not clear %d, chosen %s"),
			Side == ELaneSide::Above ? TEXT("above") : TEXT("below"),
			Corner == ELaneCorner::With ? 1 : 0,
			Frame.StartY,
			Search.RowsTried,
			Frame.RowSteps,
			Search.FreeRows.IsEmpty() ? TEXT(" none") : *Search.FreeRows,
			Search.CornersRefused,
			Search.RoutesNotClear,
			*ChosenText
		)
	);
}

TArray<FVector2D> FRerouteLanePlanner::ColumnsAt(const double Y) const
{
	const double BandTop = FMath::Min3(Y, Source.Y, Target.Y);
	const double BandBottom = FMath::Max3(Y, Source.Y, Target.Y);
	TArray<FVector2D> Merged;
	for (const FBox2D& Node : ColumnNodes)
	{
		if (Node.Max.Y <= BandTop || Node.Min.Y >= BandBottom) { continue; }
		if (!Merged.IsEmpty() && Node.Min.X <= Merged.Last().Y)
		{
			Merged.Last().Y = FMath::Max(Merged.Last().Y, Node.Max.X);
		}
		else
		{
			Merged.Add(FVector2D(Node.Min.X, Node.Max.X));
		}
	}
	return Merged;
}

TArray<FVector2D> FRerouteLanePlanner::KnotCentres(const double LastX, const double Y) const
{
	const TArray<double> Xs = Request.KnotCount > 0 ? SpreadKnotXs(LastX) : ColumnKnotXs(LastX, Y);
	TArray<FVector2D> Centres;
	for (const double X : Xs)
	{
		Centres.Add(FVector2D(X, Y));
	}
	return Centres;
}

TArray<double> FRerouteLanePlanner::SpreadKnotXs(const double LastX) const
{
	const int32 Count = Request.KnotCount;
	const double FirstX = Count == 1 ? LastX : FirstFreeX;
	TArray<double> Xs;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const double Alpha = Count == 1 ? 1.0 : static_cast<double>(Index) / static_cast<double>(Count - 1);
		Xs.Add(FMath::RoundToDouble(FMath::Lerp(FirstX, LastX, Alpha) / Microgrid) * Microgrid);
	}
	Xs.Last() = LastX;
	return Xs;
}

TArray<double> FRerouteLanePlanner::ColumnKnotXs(const double LastX, const double Y) const
{
	const double MinimumSpacing = RerouteKnotWidth + Microgrid;
	TArray<double> Xs;
	for (const double Edge : ColumnEdgesAt(Y))
	{
		const double X = FMath::RoundToDouble(Edge / Microgrid) * Microgrid;
		if (X + MinimumSpacing > LastX) { break; }
		if (!Xs.IsEmpty() && X < Xs.Last() + MinimumSpacing) { continue; }
		Xs.Add(X);
	}
	Xs.Add(LastX);
	return Xs;
}

TArray<double> FRerouteLanePlanner::ColumnEdgesAt(const double Y) const
{
	const TArray<FVector2D> Spanned = ColumnsAt(Y);
	TArray<double> Edges;
	for (const FVector2D& Column : Spanned)
	{
		Edges.Add(Column.X);
		if (Options.LaneEdges == ELaneEdges::Column) { Edges.Add(Column.Y); }
	}
	const int32 Room = Options.MaxKnots - 2;
	if (Options.LaneEdges == ELaneEdges::Column && Edges.Num() + 1 > Options.MaxKnots && Room >= 2)
	{
		Edges = SampledColumnEdges(Spanned, Room);
	}
	if (Edges.IsEmpty() || Edges.Num() + 1 > Options.MaxKnots)
	{
		const double Only = Edges.IsEmpty() ? FirstFreeX : Edges[0];
		Edges = { Only };
	}
	return Edges;
}

TArray<double> FRerouteLanePlanner::SampledColumnEdges(const TConstArrayView<FVector2D> Spanned, const int32 Room) const
{
	TArray<double> Edges = { Spanned[0].X };
	const int32 Count = Spanned.Num();
	for (int32 Index = 0; Index < FMath::Min(Count, Room); ++Index)
	{
		const int32 Column = Count <= Room ? Index : FMath::DivideAndRoundNearest(Index * (Count - 1), Room - 1);
		Edges.Add(Spanned[Column].Y);
	}
	return Edges;
}

double FRerouteLanePlanner::LastXAt(const double Y, const int32 Step) const
{
	if (Step < ExitSteps)
	{
		const TArray<FVector2D> Spanned = ColumnsAt(Y);
		for (int32 Index = Spanned.Num() - 1; Index >= 0; --Index)
		{
			if (Spanned[Index].Y < Target.X - Microgrid)
			{
				return FMath::RoundToDouble(Spanned[Index].Y / Microgrid) * Microgrid;
			}
		}
	}
	return Target.X - Microgrid * static_cast<double>(1 + 2 * FMath::Max(0, Step - ExitSteps));
}

int32 FRerouteLanePlanner::RowsFor(const int32 Cells) const { return LaneRowsForCells(Cells, Cell, Request.RowPitch); }

ELaneSide FRerouteLanePlanner::RequestedSide() const
{ return (Request.bAbove || bUpFromSource) ? ELaneSide::Above : ELaneSide::Below; }

FVector2D FRerouteLanePlanner::SpanOf(const TArray<FVector2D>& Centres) const
{
	const bool bRunOnly = bKnotRun && !Centres.IsEmpty();
	double Left = bRunOnly ? TNumericLimits<double>::Max() : FMath::Min(Source.X, Target.X);
	double Right = bRunOnly ? TNumericLimits<double>::Lowest() : FMath::Max(Source.X, Target.X);
	for (const FVector2D& Centre : Centres)
	{
		Left = FMath::Min(Left, Centre.X - KnotHalf.X);
		Right = FMath::Max(Right, Centre.X + KnotHalf.X);
	}
	return FVector2D(Left, Right);
}

TArray<FVector2D> FRerouteLanePlanner::LogicalPath(const TArray<FVector2D>& Centres) const
{
	TArray<FVector2D> Logical{ Source };
	Logical.Append(Centres);
	Logical.Add(Target);
	return Logical;
}

TArray<FVector2D> FRerouteLanePlanner::CheckedPath(const TArray<FVector2D>& Centres) const
{ return FK2RerouteRouter::BuildCheckPolyline(LogicalPath(Centres), Options.WireCheckShape); }

ELaneRow FRerouteLanePlanner::PlannedRowAt(const double Y, const TArray<FVector2D>& Centres) const
{
	if (!bKnotRun) { return LaneRowAt(Lanes, Y, SpanOf(Centres)); }
	return IsKnotRunTaken(Y, Centres) ? ELaneRow::Taken : ELaneRow::Free;
}

bool FRerouteLanePlanner::IsKnotRunTaken(const double Y, const TArray<FVector2D>& Centres) const
{
	FRunProbe Probe;
	Probe.Y = Y;
	Probe.Reach = KnotHalf.Y + Microgrid;
	Probe.Span = SpanOf(Centres);
	Probe.Path = CheckedPath(Centres);
	Probe.OwnRun = FBox2D(FVector2D(Probe.Span.X, Y - Probe.Reach), FVector2D(Probe.Span.Y, Y + Probe.Reach));
	for (const FRerouteLane& Lane : Lanes)
	{
		if (FMath::IsNearlyEqual(Lane.Y, Y) && LaneBlocksRun(Lane, Probe)) { return true; }
	}
	return false;
}

bool FRerouteLanePlanner::LaneBlocksRun(const FRerouteLane& Lane, const FRunProbe& Probe) const
{
	if (Lane.Right + Cell > Probe.Span.X && Lane.Left - Cell < Probe.Span.Y) { return true; }
	const FBox2D LaneRun(FVector2D(Lane.Left, Probe.Y - Probe.Reach), FVector2D(Lane.Right, Probe.Y + Probe.Reach));
	if (SegmentsContactWithBoxInterior(Probe.Path, LaneRun) == EPolylineBoxContact::EntersInterior) { return true; }
	if (Lane.Path.IsEmpty()) { return false; }
	if (SegmentsContactWithBoxInterior(Lane.Path, Probe.OwnRun) == EPolylineBoxContact::EntersInterior) { return true; }
	const TPair<FBox2D, TArray<FVector2D>> Other(PolylineBounds(Lane.Path), Lane.Path);
	return CountPolylineCrossings(Probe.Path, TConstArrayView<TPair<FBox2D, TArray<FVector2D>>>(&Other, 1)) > 0;
}

bool FRerouteLanePlanner::LaneIsFree(const double Y, const TArray<FVector2D>& Centres) const
{
	if (RowBesideObstacles(Obstacles, Y, NodeSpanFor(Centres), Cell) == ELaneRow::Taken) { return false; }
	return PlannedRowAt(Y, Centres) == ELaneRow::Free;
}

FVector2D FRerouteLanePlanner::NodeSpanFor(const TArray<FVector2D>& Centres) const
{
	if (!Request.bClearUnderReroutesOnly || Centres.IsEmpty()) { return SpanOf(Centres); }
	return FVector2D(Centres[0].X - KnotHalf.X - Cell, Centres.Last().X + KnotHalf.X + Cell);
}

bool FRerouteLanePlanner::RouteIsClear(const TArray<FVector2D>& Centres) const
{
	const TArray<FVector2D> Rendered = CheckedPath(Centres);
	const FBoundedPolyline Checked = MakeBoundedPolyline(Rendered);
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { continue; }
		if (BoundedPolylineContact(Checked, Obstacle.Value) == EPolylineBoxContact::EntersInterior) { return false; }
	}
	return !Request.ForeignComponentBoxes.ContainsByPredicate(
		[&Checked](const FBox2D& Box)
		{ return BoundedPolylineContact(Checked, Box) == EPolylineBoxContact::EntersInterior; }
	);
}

bool FRerouteLanePlanner::EntersForeignSlice(const TArray<FVector2D>& Centres) const
{
	return SliceBoxesContact(LogicalPath(Centres), Request.SliceForeignBoxes, Options.WireCheckShape)
		== EPolylineBoxContact::EntersInterior;
}

bool FRerouteLanePlanner::KnotOnObstacle(const FVector2D& Centre) const
{
	const FBox2D Knot(Centre - KnotHalf, Centre + KnotHalf);
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (Obstacle.Value.Intersect(Knot)) { return true; }
	}
	return false;
}

bool FRerouteLanePlanner::AnyKnotOnObstacle(const TArray<FVector2D>& Centres) const
{
	return Centres.ContainsByPredicate([this](const FVector2D& Centre) { return KnotOnObstacle(Centre); });
}

bool FRerouteLanePlanner::AnyKnotInForeignBox(const TArray<FVector2D>& Centres) const
{
	return Centres.ContainsByPredicate(
		[this](const FVector2D& Centre)
		{ return PointInsideAnyBox(Centre, Request.ForeignBoxes) == EPointInBoxes::Inside; }
	);
}

bool FRerouteLanePlanner::AnyKnotOnObstacleOrForeignBox(const TArray<FVector2D>& Centres) const
{
	return Centres.ContainsByPredicate(
		[this](const FVector2D& Centre)
		{ return KnotOnObstacle(Centre) || PointInsideAnyBox(Centre, Request.ForeignBoxes) == EPointInBoxes::Inside; }
	);
}

double FRerouteLanePlanner::TravelAt(const double Y) const
{ return FMath::Abs(Y - Source.Y) + FMath::Abs(Y - Target.Y); }

double FRerouteLanePlanner::Travel(const TArray<FVector2D>& Centres) const
{ return FMath::Abs(Centres[0].Y - Source.Y) + FMath::Abs(Centres[0].Y - Target.Y); }

int32 FRerouteLanePlanner::Crossings(const TArray<FVector2D>& Centres) const
{ return CountPolylineCrossings(CheckedPath(Centres), Request.OtherWires); }

void FRerouteLanePlanner::AddLane(const TArray<FVector2D>& Centres)
{
	const FVector2D Span = SpanOf(Centres);
	Lanes.Add(FRerouteLane{ Centres[0].Y, Span.X, Span.Y, bKnotRun ? CheckedPath(Centres) : TArray<FVector2D>() });
}

[[nodiscard]]
FLanePlan PlanRerouteLane(
	const FLaneRequest& Request,
	const TMap<UEdGraphNode*, FBox2D>& Obstacles,
	TArray<FRerouteLane>& Lanes,
	const FLanePlanOptions& Options
)
{ return FRerouteLanePlanner(Request, Obstacles, Lanes, Options).Plan(); }

[[nodiscard]]
TPair<FBox2D, TArray<FVector2D>> MakeCheckedWire(TArray<FVector2D> Drawn)
{
	const FBox2D Bounds = PolylineBounds(Drawn);
	return TPair<FBox2D, TArray<FVector2D>>(Bounds, MoveTemp(Drawn));
}

struct FAuthoredLaneChainInputs
{
	TConstArrayView<FAuthoredLaneChain> Chains;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	const TMap<UEdGraphNode*, FBox2D>& Obstacles;
	double Cell = 0.0;
	double Microgrid = 0.0;
	TConstArrayView<FKnotNetBand> Bands;
	const TArray<TPair<FBox2D, TArray<FVector2D>>>* OtherWires = nullptr;
	const FSliceBoxes* SliceBoxes = nullptr;
	EWireCheckShape WireCheckShape = EWireCheckShape::Spline;
};

struct FAuthoredLaneChainOutputs
{
	TArray<FRerouteLane>& Lanes;
	TArray<FString>& Diagnostics;
};

class FAuthoredLaneChainPlacer
{
public:
	FAuthoredLaneChainPlacer(const FAuthoredLaneChainInputs& InInputs, const FAuthoredLaneChainOutputs& InOutputs)
		: Inputs(InInputs)
		, Outputs(InOutputs)
	{
	}

	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> Place()
	{
		for (const FAuthoredLaneChain& Chain : Inputs.Chains)
		{
			PlaceChain(Chain);
		}
		return MoveTemp(Placed);
	}

private:
	void PlaceChain(const FAuthoredLaneChain& Chain);
	[[nodiscard]]
	TOptional<FLaneRequest> MakeRequest(const FAuthoredLaneChain& Chain);
	[[nodiscard]]
	TOptional<FVector2D> RecordedPinAnchor(const UEdGraphPin* Pin) const;
	void AddCommentAndSliceLimits(FLaneRequest& Request) const;
	void AddOtherWires(FLaneRequest& Request);
	[[nodiscard]]
	bool IsChainPath(const TArray<FVector2D>& Path) const;
	[[nodiscard]]
	FLanePlanOptions ChainLaneOptions(const FAuthoredLaneChain& Chain) const;
	void RecordChainWire(const FLaneRequest& Request, const TArray<FVector2D>& Centres);
	void ReportUnclearLane(const FAuthoredLaneChain& Chain, ELaneClearance Clearance) const;
	void PlaceKnots(const FAuthoredLaneChain& Chain, const TArray<FVector2D>& Centres);
	[[nodiscard]]
	bool ComparesOtherWires() const
	{ return Inputs.OtherWires != nullptr; }

	const FAuthoredLaneChainInputs& Inputs;
	FAuthoredLaneChainOutputs Outputs;
	TMap<UEdGraphNode*, FVector2D> Placed;
	TArray<TPair<FBox2D, TArray<FVector2D>>> PlacedChainWires;
	TArray<TPair<FVector2D, FVector2D>> PlacedChainEnds;
};

void FAuthoredLaneChainPlacer::PlaceChain(const FAuthoredLaneChain& Chain)
{
	const TOptional<FLaneRequest> Request = MakeRequest(Chain);
	if (!Request.IsSet()) { return; }
	const FLanePlan ChainLane = PlanRerouteLane(*Request, Inputs.Obstacles, Outputs.Lanes, ChainLaneOptions(Chain));
	if (ChainLane.Centres.Num() != Chain.Knots.Num()) { return; }
	RecordChainWire(*Request, ChainLane.Centres);
	ReportUnclearLane(Chain, ChainLane.Clearance);
	PlaceKnots(Chain, ChainLane.Centres);
}

TOptional<FLaneRequest> FAuthoredLaneChainPlacer::MakeRequest(const FAuthoredLaneChain& Chain)
{
	const TOptional<FVector2D> Source = RecordedPinAnchor(Chain.OutputPin);
	if (!Source.IsSet()) { return {}; }
	const TOptional<FVector2D> Target = RecordedPinAnchor(Chain.InputPin);
	if (!Target.IsSet()) { return {}; }
	FLaneRequest Request;
	Request.Key = Chain.Key;
	Request.Source = *Source;
	Request.Target = *Target;
	Request.SourceNode = Chain.OutputPin->GetOwningNodeUnchecked();
	Request.TargetNode = Chain.InputPin->GetOwningNodeUnchecked();
	Request.bAbove = Chain.InputPin->PinName == UEdGraphSchema_K2::PN_Self;
	Request.KnotCount = Chain.Knots.Num();
	AddCommentAndSliceLimits(Request);
	AddOtherWires(Request);
	return MoveTemp(Request);
}

TOptional<FVector2D> FAuthoredLaneChainPlacer::RecordedPinAnchor(const UEdGraphPin* Pin) const
{
	const FVector2D* Position = Inputs.Positions.Find(Pin->GetOwningNodeUnchecked());
	const FAdapterPinRecord* Record = Inputs.PinRecords.Find(Pin);
	if (Position == nullptr || Record == nullptr) { return {}; }
	return *Position + Record->Offset;
}

void FAuthoredLaneChainPlacer::AddCommentAndSliceLimits(FLaneRequest& Request) const
{
	const TArray<const UEdGraphNode*> Ends{ Request.SourceNode, Request.TargetNode };
	if (const FKnotNetBand* Band = FindKnotNetBand(Inputs.Bands, Ends))
	{
		Request.Rows = FVector2D(Band->Top, Band->Bottom);
		Request.ForeignBoxes = ForeignCommentBoxes(Inputs.Bands, Ends, *Band);
	}
	Request.SliceForeignBoxes = ForeignSliceBoxes(Inputs.SliceBoxes, Ends);
}

void FAuthoredLaneChainPlacer::AddOtherWires(FLaneRequest& Request)
{
	if (!ComparesOtherWires()) { return; }
	PlacedChainEnds.Emplace(Request.Source, Request.Target);
	for (const TPair<FBox2D, TArray<FVector2D>>& Wire : *Inputs.OtherWires)
	{
		if (!IsChainPath(Wire.Value)) { Request.OtherWires.Add(Wire); }
	}
	Request.OtherWires.Append(PlacedChainWires);
}

bool FAuthoredLaneChainPlacer::IsChainPath(const TArray<FVector2D>& Path) const
{
	if (Path.IsEmpty()) { return false; }
	return PlacedChainEnds.ContainsByPredicate(
		[&Path](const TPair<FVector2D, FVector2D>& Ends)
		{ return Path[0].Equals(Ends.Key, 1.0) && Path.Last().Equals(Ends.Value, 1.0); }
	);
}

FLanePlanOptions FAuthoredLaneChainPlacer::ChainLaneOptions(const FAuthoredLaneChain& Chain) const
{
	FLanePlanOptions Options;
	Options.Cell = Inputs.Cell;
	Options.Microgrid = Inputs.Microgrid;
	Options.LaneEdges = ELaneEdges::Ordinary;
	Options.MaxKnots = Chain.Knots.Num();
	Options.UnclearLane = EUnclearLane::Accept;
	Options.OtherSide = ComparesOtherWires() ? ELaneOtherSide::FewerCrossings : ELaneOtherSide::Off;
	Options.WireCheckShape = Inputs.WireCheckShape;
	return Options;
}

void FAuthoredLaneChainPlacer::RecordChainWire(const FLaneRequest& Request, const TArray<FVector2D>& Centres)
{
	if (!ComparesOtherWires()) { return; }
	TArray<FVector2D> Logical{ Request.Source };
	Logical.Append(Centres);
	Logical.Add(Request.Target);
	PlacedChainWires.Add(MakeCheckedWire(FK2RerouteRouter::BuildCheckPolyline(Logical, Inputs.WireCheckShape)));
}

void FAuthoredLaneChainPlacer::ReportUnclearLane(const FAuthoredLaneChain& Chain, const ELaneClearance Clearance) const
{
	if (Clearance == ELaneClearance::Clear) { return; }
	Outputs.Diagnostics.Add(
		FString::Printf(TEXT("Reroute lane for '%s' passes under a node; no clear lane was found nearby."), *Chain.Key)
	);
}

void FAuthoredLaneChainPlacer::PlaceKnots(const FAuthoredLaneChain& Chain, const TArray<FVector2D>& Centres)
{
	const FVector2D KnotHalf(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	for (int32 Index = 0; Index < Chain.Knots.Num(); ++Index)
	{
		const FVector2D TopLeft = Centres[Index] - KnotHalf;
		Placed.Add(Chain.Knots[Index], FVector2D(FMath::RoundToDouble(TopLeft.X), FMath::RoundToDouble(TopLeft.Y)));
	}
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredLaneChains(
	const FAuthoredLaneChainInputs& Inputs, const FAuthoredLaneChainOutputs& Outputs
)
{ return FAuthoredLaneChainPlacer(Inputs, Outputs).Place(); }

class FAuthoredKnotChains
{
public:
	FAuthoredKnotChains(
		TConstArrayView<FAdapterNodeRecord> Nodes,
		TConstArrayView<FAdapterEdgeRecord> Edges,
		const TMap<const UEdGraphPin*, FAdapterPinRecord>& InPinRecords,
		const TMap<UEdGraphNode*, FVector2D>& InPositions
	);

	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> AlignToReaderColumns() const;

private:
	struct FKnotAnchor
	{
		UEdGraphNode* Knot = nullptr;
		double PinX = 0.0;
		EEdGraphPinDirection KnotPin = EGPD_Output;
	};

	void IndexEdge(const FAdapterEdgeRecord& Edge);
	[[nodiscard]]
	bool IsKnot(UEdGraphNode* Node) const
	{ return Knots.Contains(Node); }
	[[nodiscard]]
	bool IsStablyBefore(const UEdGraphNode& Left, const UEdGraphNode& Right) const;
	[[nodiscard]]
	bool IsReaderEdge(const FAdapterEdgeRecord& Edge) const;
	[[nodiscard]]
	bool HasReaderBeforeLastKnot(TConstArrayView<UEdGraphNode*> Chain) const;
	[[nodiscard]]
	FString StableKeyOf(const UEdGraphNode& Node) const;
	[[nodiscard]]
	TOptional<double> PinX(const UEdGraphPin* Pin) const;
	[[nodiscard]]
	TOptional<double> RightmostOutputPinX(const UEdGraphNode& Node, double NodeX) const;
	[[nodiscard]]
	TOptional<double> RightEdgeX(const UEdGraphNode& Node, double NodeX) const;
	[[nodiscard]]
	TOptional<double> OutputColumnX(const UEdGraphNode& Node) const;
	[[nodiscard]]
	TArray<const FAdapterEdgeRecord*> ReaderEdges(UEdGraphNode& Knot) const;
	[[nodiscard]]
	TOptional<double> LeftmostReaderInputX(UEdGraphNode& Knot) const;
	[[nodiscard]]
	TOptional<double> RightmostReaderOutputX(UEdGraphNode& Knot) const;
	[[nodiscard]]
	TOptional<double> SourceOutputX(UEdGraphNode& Knot) const;
	[[nodiscard]]
	TArray<UEdGraphNode*> ChainStarts() const;
	[[nodiscard]]
	UEdGraphNode* SoleNextKnot(UEdGraphNode& Knot) const;
	[[nodiscard]]
	TArray<UEdGraphNode*> WalkChain(UEdGraphNode& Start, TSet<UEdGraphNode*>& Visited) const;
	[[nodiscard]]
	TArray<FKnotAnchor> BranchingAnchors(TConstArrayView<UEdGraphNode*> Chain) const;
	[[nodiscard]]
	TArray<FKnotAnchor> PassThroughAnchors(TConstArrayView<UEdGraphNode*> Chain) const;
	[[nodiscard]]
	double KnotPinOffsetX(const UEdGraphNode& Knot, EEdGraphPinDirection Direction) const;
	void AddAlignedPosition(const FKnotAnchor& Anchor, TMap<UEdGraphNode*, FVector2D>& Moved) const;

	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	TMap<UEdGraphNode*, const FAdapterNodeRecord*> NodeRecords;
	TSet<UEdGraphNode*> Knots;
	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> IncomingEdges;
	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> OutgoingEdges;
	TMap<UEdGraphNode*, TArray<UEdGraphNode*>> KnotPredecessors;
	TMap<UEdGraphNode*, TArray<UEdGraphNode*>> KnotSuccessors;
};

FAuthoredKnotChains::FAuthoredKnotChains(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& InPinRecords,
	const TMap<UEdGraphNode*, FVector2D>& InPositions
)
	: PinRecords(InPinRecords)
	, Positions(InPositions)
{
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		NodeRecords.Add(Node.Node, &Node);
		if (Node.Node != nullptr && Node.Node->IsA<UK2Node_Knot>()) { Knots.Add(Node.Node); }
	}
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		IndexEdge(Edge);
	}
	for (TPair<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>& Pair : IncomingEdges)
	{
		Pair.Value.Sort([](const FAdapterEdgeRecord& Left, const FAdapterEdgeRecord& Right)
						{ return Left.Key < Right.Key; });
	}
}

void FAuthoredKnotChains::IndexEdge(const FAdapterEdgeRecord& Edge)
{
	UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
	UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	if (IsKnot(Source)) { OutgoingEdges.FindOrAdd(Source).Add(&Edge); }
	if (IsKnot(Target)) { IncomingEdges.FindOrAdd(Target).Add(&Edge); }
	if (IsKnot(Source) && IsKnot(Target))
	{
		KnotSuccessors.FindOrAdd(Source).AddUnique(Target);
		KnotPredecessors.FindOrAdd(Target).AddUnique(Source);
	}
}

FString FAuthoredKnotChains::StableKeyOf(const UEdGraphNode& Node) const
{
	const FAdapterNodeRecord* const* Record = NodeRecords.Find(&Node);
	return Record != nullptr ? (*Record)->Key : Node.GetName();
}

bool FAuthoredKnotChains::IsStablyBefore(const UEdGraphNode& Left, const UEdGraphNode& Right) const
{ return StableKeyOf(Left) < StableKeyOf(Right); }

bool FAuthoredKnotChains::IsReaderEdge(const FAdapterEdgeRecord& Edge) const
{
	UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	return Target != nullptr && !IsKnot(Target);
}

TOptional<double> FAuthoredKnotChains::PinX(const UEdGraphPin* Pin) const
{
	if (Pin == nullptr) { return {}; }
	const FVector2D* Position = Positions.Find(Pin->GetOwningNodeUnchecked());
	const FAdapterPinRecord* Record = PinRecords.Find(Pin);
	if (Position == nullptr || Record == nullptr) { return {}; }
	return Position->X + Record->Offset.X;
}

TOptional<double> FAuthoredKnotChains::RightmostOutputPinX(const UEdGraphNode& Node, const double NodeX) const
{
	TOptional<double> Rightmost;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
		if (const FAdapterPinRecord* Record = PinRecords.Find(Pin))
		{
			const double X = NodeX + Record->Offset.X;
			Rightmost = FMath::Max(Rightmost.Get(X), X);
		}
	}
	return Rightmost;
}

TOptional<double> FAuthoredKnotChains::RightEdgeX(const UEdGraphNode& Node, const double NodeX) const
{
	const FAdapterNodeRecord* const* Record = NodeRecords.Find(&Node);
	if (Record == nullptr) { return {}; }
	return NodeX + (*Record)->Size.X;
}

TOptional<double> FAuthoredKnotChains::OutputColumnX(const UEdGraphNode& Node) const
{
	const FVector2D* Position = Positions.Find(&Node);
	if (Position == nullptr) { return {}; }
	const TOptional<double> PinColumn = RightmostOutputPinX(Node, Position->X);
	return PinColumn.IsSet() ? PinColumn : RightEdgeX(Node, Position->X);
}

TArray<const FAdapterEdgeRecord*> FAuthoredKnotChains::ReaderEdges(UEdGraphNode& Knot) const
{
	const TArray<const FAdapterEdgeRecord*>* KnotEdges = OutgoingEdges.Find(&Knot);
	if (KnotEdges == nullptr) { return {}; }
	return KnotEdges->FilterByPredicate([this](const FAdapterEdgeRecord* Edge) { return IsReaderEdge(*Edge); });
}

TOptional<double> FAuthoredKnotChains::LeftmostReaderInputX(UEdGraphNode& Knot) const
{
	TOptional<double> Leftmost;
	for (const FAdapterEdgeRecord* Edge : ReaderEdges(Knot))
	{
		const TOptional<double> X = PinX(Edge->InputPin);
		if (X.IsSet()) { Leftmost = FMath::Min(Leftmost.Get(*X), *X); }
	}
	return Leftmost;
}

TOptional<double> FAuthoredKnotChains::RightmostReaderOutputX(UEdGraphNode& Knot) const
{
	TOptional<double> Rightmost;
	for (const FAdapterEdgeRecord* Edge : ReaderEdges(Knot))
	{
		const TOptional<double> X = OutputColumnX(*Edge->InputPin->GetOwningNodeUnchecked());
		if (X.IsSet()) { Rightmost = FMath::Max(Rightmost.Get(*X), *X); }
	}
	return Rightmost;
}

TOptional<double> FAuthoredKnotChains::SourceOutputX(UEdGraphNode& Knot) const
{
	const TArray<const FAdapterEdgeRecord*>* Incoming = IncomingEdges.Find(&Knot);
	if (Incoming == nullptr) { return {}; }
	for (const FAdapterEdgeRecord* Edge : *Incoming)
	{
		UEdGraphNode* Source = Edge->OutputPin != nullptr ? Edge->OutputPin->GetOwningNodeUnchecked() : nullptr;
		if (Source == nullptr || IsKnot(Source)) { continue; }
		const TOptional<double> X = PinX(Edge->OutputPin);
		if (X.IsSet()) { return X; }
	}
	return {};
}

TArray<UEdGraphNode*> FAuthoredKnotChains::ChainStarts() const
{
	TArray<UEdGraphNode*> Starts;
	for (UEdGraphNode* Knot : Knots)
	{
		if (!KnotPredecessors.Contains(Knot)) { Starts.Add(Knot); }
	}
	Starts.Sort([this](const UEdGraphNode& Left, const UEdGraphNode& Right) { return IsStablyBefore(Left, Right); });
	return Starts;
}

UEdGraphNode* FAuthoredKnotChains::SoleNextKnot(UEdGraphNode& Knot) const
{
	const TArray<UEdGraphNode*>* Successors = KnotSuccessors.Find(&Knot);
	if (Successors == nullptr || Successors->Num() != 1) { return nullptr; }
	UEdGraphNode* Next = (*Successors)[0];
	const TArray<UEdGraphNode*>* NextPredecessors = KnotPredecessors.Find(Next);
	if (NextPredecessors == nullptr || NextPredecessors->Num() != 1) { return nullptr; }
	return Next;
}

TArray<UEdGraphNode*> FAuthoredKnotChains::WalkChain(UEdGraphNode& Start, TSet<UEdGraphNode*>& Visited) const
{
	TArray<UEdGraphNode*> Chain;
	for (UEdGraphNode* Current = &Start; Current != nullptr && !Visited.Contains(Current); Current = SoleNextKnot(*Current))
	{
		Visited.Add(Current);
		Chain.Add(Current);
	}
	return Chain;
}

bool FAuthoredKnotChains::HasReaderBeforeLastKnot(const TConstArrayView<UEdGraphNode*> Chain) const
{
	for (int32 Index = 0; Index + 1 < Chain.Num(); ++Index)
	{
		if (LeftmostReaderInputX(*Chain[Index]).IsSet()) { return true; }
	}
	return false;
}

TArray<FAuthoredKnotChains::FKnotAnchor> FAuthoredKnotChains::BranchingAnchors(const TConstArrayView<UEdGraphNode*> Chain) const
{
	TArray<FKnotAnchor> Anchors;
	if (const TOptional<double> X = LeftmostReaderInputX(*Chain[0])) { Anchors.Add({ Chain[0], *X, EGPD_Output }); }
	for (int32 Index = 1; Index < Chain.Num(); ++Index)
	{
		if (const TOptional<double> X = RightmostReaderOutputX(*Chain[Index - 1]))
		{
			Anchors.Add({ Chain[Index], *X, EGPD_Output });
		}
	}
	return Anchors;
}

TArray<FAuthoredKnotChains::FKnotAnchor> FAuthoredKnotChains::PassThroughAnchors(const TConstArrayView<UEdGraphNode*> Chain) const
{
	TArray<FKnotAnchor> Anchors;
	if (Chain.Num() > 1)
	{
		if (const TOptional<double> X = SourceOutputX(*Chain[0])) { Anchors.Add({ Chain[0], *X, EGPD_Input }); }
	}
	if (const TOptional<double> X = LeftmostReaderInputX(*Chain.Last()))
	{
		Anchors.Add({ Chain.Last(), *X, EGPD_Output });
	}
	return Anchors;
}

double FAuthoredKnotChains::KnotPinOffsetX(const UEdGraphNode& Knot, const EEdGraphPinDirection Direction) const
{
	for (const UEdGraphPin* Pin : Knot.Pins)
	{
		if (Pin == nullptr || Pin->Direction != Direction) { continue; }
		if (const FAdapterPinRecord* Record = PinRecords.Find(Pin)) { return Record->Offset.X; }
	}
	return RerouteKnotWidth * 0.5;
}

void FAuthoredKnotChains::AddAlignedPosition(const FKnotAnchor& Anchor, TMap<UEdGraphNode*, FVector2D>& Moved) const
{
	const FVector2D* Position = Positions.Find(Anchor.Knot);
	if (Position == nullptr) { return; }
	const double KnotX = Anchor.PinX - KnotPinOffsetX(*Anchor.Knot, Anchor.KnotPin);
	const FVector2D Aligned(static_cast<double>(FMath::RoundToInt(KnotX)), Position->Y);
	if (!Position->Equals(Aligned, ReadabilityEpsilon)) { Moved.Add(Anchor.Knot, Aligned); }
}

TMap<UEdGraphNode*, FVector2D> FAuthoredKnotChains::AlignToReaderColumns() const
{
	TMap<UEdGraphNode*, FVector2D> Moved;
	TSet<UEdGraphNode*> Visited;
	for (UEdGraphNode* Start : ChainStarts())
	{
		const TArray<UEdGraphNode*> Chain = WalkChain(*Start, Visited);
		if (Chain.IsEmpty()) { continue; }
		const TArray<FKnotAnchor> Anchors = HasReaderBeforeLastKnot(Chain) ? BranchingAnchors(Chain)
																		   : PassThroughAnchors(Chain);
		for (const FKnotAnchor& Anchor : Anchors)
		{
			AddAlignedPosition(Anchor, Moved);
		}
	}
	return Moved;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> BuildAuthoredRerouteColumnAlignments(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{ return FAuthoredKnotChains(Nodes, Edges, PinRecords, Positions).AlignToReaderColumns(); }

struct FAuthoredKnotNet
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

using FAuthoredKnotPlacement = TMap<UEdGraphNode*, FVector2D>;

struct FAuthoredKnotNetSearch
{
	FAuthoredKnotNetSearch(const FAuthoredKnotNet& InNet, const TArray<const FAdapterEdgeRecord*>& InWires)
		: Net(InNet)
		, Wires(InWires)
	{
	}

	const FAuthoredKnotNet& Net;
	const TArray<const FAdapterEdgeRecord*>& Wires;
	const FKnotNetBand* Band = nullptr;
	TArray<FBox2D> ForeignBoxes;
	bool bAbove = false;
	double Step = 0.0;
	double StartY = 0.0;
	bool bExecNet = false;
	int32 BestDefects = 0;
	TOptional<double> BestY;
	FAuthoredKnotPlacement Best;
};

struct FPlacedKnotWire
{
	UEdGraphNode* Source = nullptr;
	UEdGraphNode* Target = nullptr;
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
};

struct FAuthoredKnotNetInputs
{
	TConstArrayView<FAdapterEdgeRecord> Edges;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	const TMap<UEdGraphNode*, FBox2D>& Obstacles;
	const TSet<const UEdGraphNode*>& Excluded;
	double Cell = 0.0;
	ECurrentPositions CurrentPositions = ECurrentPositions::Respect;
	TConstArrayView<FKnotNetBand> Bands;
	const FSliceBoxes* SliceBoxes = nullptr;
	EWireCheckShape WireCheckShape = EWireCheckShape::Spline;
};

class FAuthoredKnotNetPlacer
{
public:
	FAuthoredKnotNetPlacer(const FAuthoredKnotNetInputs& InInputs, TArray<FRerouteLane>& InLanes)
		: Inputs(InInputs)
		, Lanes(InLanes)
	{
	}

	FAuthoredKnotNetPlacer(const FAuthoredKnotNetPlacer&) = delete;
	FAuthoredKnotNetPlacer& operator=(const FAuthoredKnotNetPlacer&) = delete;

	[[nodiscard]]
	FAuthoredKnotPlacement Place();

private:
	static constexpr int32 MaximumLaneSteps = 256;
	static constexpr int32 LanesTried = 4;
	static constexpr double StraightKnotGap = 16.0;
	static constexpr int32 StraightKnotNudges = 4;
	static constexpr int32 ContainedRows = 32;

	void BuildNets();
	void AddNetKnots();
	void JoinLinkedKnots();
	void GroupKnotsIntoNets();
	void MeasureNetEnds();
	void SortRoots();
	void CollectNetWires();

	[[nodiscard]]
	bool IsNetKnot(UEdGraphNode* Node) const;
	[[nodiscard]]
	UEdGraphNode* FindRoot(UEdGraphNode* Node) const;

	void PlaceNet(UEdGraphNode* Root);
	[[nodiscard]]
	FAuthoredKnotNetSearch StartSearch(const FAuthoredKnotNet& Net, const TArray<const FAdapterEdgeRecord*>& Wires) const;
	void TryStraightRow(FAuthoredKnotNetSearch& Search) const;
	void NudgeKnotOffObstacles(const FAuthoredKnotNet& Net, FVector2D& KnotTopLeft) const;
	void TryRowsBetweenPins(FAuthoredKnotNetSearch& Search) const;
	void TryLanes(FAuthoredKnotNetSearch& Search, double FirstY, double LaneStepY) const;
	void TryOtherSide(FAuthoredKnotNetSearch& Search) const;
	void OfferRow(FAuthoredKnotNetSearch& Search, double Y, FAuthoredKnotPlacement Placement) const;
	void KeepInsideCommentBand(FAuthoredKnotNetSearch& Search) const;
	void ChooseBandRow(FAuthoredKnotNetSearch& Search) const;
	void KeepOutOfForeignSlices(FAuthoredKnotNetSearch& Search) const;
	void MoveToContainedRow(
		FAuthoredKnotNetSearch& Search, TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Kept
	) const;
	void Commit(const FAuthoredKnotNetSearch& Search);

	[[nodiscard]]
	FAuthoredKnotPlacement AtRow(const FAuthoredKnotNet& Net, double CentreY) const;
	[[nodiscard]]
	FAuthoredKnotPlacement CurrentPlacement(const FAuthoredKnotNet& Net) const;
	[[nodiscard]]
	FVector2D TopLeftIn(const FAuthoredKnotPlacement& Placement, UEdGraphNode* Node) const;
	[[nodiscard]]
	TOptional<FPlacedKnotWire> PlaceWire(const FAdapterEdgeRecord& Edge, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	ELaneRow NetLaneAt(const FAuthoredKnotNet& Net, double Y) const;
	[[nodiscard]]
	ELaneRow NetRowAt(const FAuthoredKnotNet& Net, double Y, double Clearance) const;
	[[nodiscard]]
	EPointInBoxes PlacementInForeignBoxes(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	bool LeavesBand(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	bool EntersSlices(
		const FAuthoredKnotNetSearch& Search, TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Placement
	) const;
	[[nodiscard]]
	int32 CountDefects(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	int32 CountKnotsOnObstacles(const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	int32 CountOverlappingKnots(const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	int32 CountWiresThroughObstacles(const TArray<const FAdapterEdgeRecord*>& Wires, const FAuthoredKnotPlacement& Placement) const;

	const FAuthoredKnotNetInputs& Inputs;
	TArray<FRerouteLane>& Lanes;
	TMap<UEdGraphNode*, UEdGraphNode*> Parent;
	TMap<UEdGraphNode*, FAuthoredKnotNet> Nets;
	TArray<UEdGraphNode*> Roots;
	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> NetEdges;
	FAuthoredKnotPlacement Moved;
	bool bTryOtherSide = CVarAuthoredReroutesTryOtherSide.GetValueOnGameThread() != 0;
	bool bBetweenRows = CVarAuthoredReroutesBetweenPinRows.GetValueOnGameThread() != 0;
};

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::Place()
{
	BuildNets();
	for (UEdGraphNode* Root : Roots)
	{
		PlaceNet(Root);
	}
	return MoveTemp(Moved);
}

void FAuthoredKnotNetPlacer::BuildNets()
{
	AddNetKnots();
	JoinLinkedKnots();
	GroupKnotsIntoNets();
	MeasureNetEnds();
	SortRoots();
	CollectNetWires();
}

bool FAuthoredKnotNetPlacer::IsNetKnot(UEdGraphNode* Node) const
{
	return Node != nullptr && Node->IsA<UK2Node_Knot>() && Inputs.Positions.Contains(Node)
		&& !Inputs.Excluded.Contains(Node);
}

UEdGraphNode* FAuthoredKnotNetPlacer::FindRoot(UEdGraphNode* Node) const
{
	while (Parent.FindChecked(Node) != Node)
	{
		Node = Parent.FindChecked(Node);
	}
	return Node;
}

void FAuthoredKnotNetPlacer::AddNetKnots()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		for (UEdGraphNode* Node : { Edge.OutputPin->GetOwningNodeUnchecked(), Edge.InputPin->GetOwningNodeUnchecked() })
		{
			if (IsNetKnot(Node) && !Parent.Contains(Node)) { Parent.Add(Node, Node); }
		}
	}
}

void FAuthoredKnotNetPlacer::JoinLinkedKnots()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		if (!IsNetKnot(Source) || !IsNetKnot(Target)) { continue; }
		UEdGraphNode* A = FindRoot(Source);
		UEdGraphNode* B = FindRoot(Target);
		if (A == B) { continue; }
		if (A->GetName() < B->GetName()) { Parent[B] = A; }
		else
		{
			Parent[A] = B;
		}
	}
}

void FAuthoredKnotNetPlacer::GroupKnotsIntoNets()
{
	for (const TPair<UEdGraphNode*, UEdGraphNode*>& Entry : Parent)
	{
		FAuthoredKnotNet& Net = Nets.FindOrAdd(FindRoot(Entry.Key));
		Net.Knots.Add(Entry.Key);
		const FVector2D& Position = Inputs.Positions.FindChecked(Entry.Key);
		Net.Left = FMath::Min(Net.Left, Position.X);
		Net.Right = FMath::Max(Net.Right, Position.X + RerouteKnotWidth);
	}
}

void FAuthoredKnotNetPlacer::MeasureNetEnds()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		const bool bSourceKnot = Parent.Contains(Source);
		const bool bTargetKnot = Parent.Contains(Target);
		if (bSourceKnot == bTargetKnot) { continue; }
		UEdGraphPin* Pin = bSourceKnot ? Edge.InputPin : Edge.OutputPin;
		UEdGraphNode* Owner = Pin->GetOwningNodeUnchecked();
		const FVector2D* Position = Inputs.Positions.Find(Owner);
		const FAdapterPinRecord* Record = Inputs.PinRecords.Find(Pin);
		FAuthoredKnotNet& Net = Nets.FindChecked(FindRoot(bSourceKnot ? Source : Target));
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
}

void FAuthoredKnotNetPlacer::SortRoots()
{
	Nets.GetKeys(Roots);
	Roots.Sort([](const UEdGraphNode& A, const UEdGraphNode& B) { return A.GetName() < B.GetName(); });
}

void FAuthoredKnotNetPlacer::CollectNetWires()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Knot = Parent.Contains(Source) ? Source : (Parent.Contains(Target) ? Target : nullptr);
		if (Knot != nullptr) { NetEdges.FindOrAdd(FindRoot(Knot)).Add(&Edge); }
	}
}

void FAuthoredKnotNetPlacer::PlaceNet(UEdGraphNode* Root)
{
	const FAuthoredKnotNet& Net = Nets.FindChecked(Root);
	if (Net.PinBottom == TNumericLimits<double>::Lowest()) { return; }
	FAuthoredKnotNetSearch Search = StartSearch(Net, NetEdges.FindChecked(Root));
	TryStraightRow(Search);
	TryRowsBetweenPins(Search);
	TryLanes(Search, Search.StartY, Search.Step);
	TryOtherSide(Search);
	KeepInsideCommentBand(Search);
	KeepOutOfForeignSlices(Search);
	Commit(Search);
}

FAuthoredKnotNetSearch FAuthoredKnotNetPlacer::StartSearch(
	const FAuthoredKnotNet& Net, const TArray<const FAdapterEdgeRecord*>& Wires
) const
{
	const double Cell = Inputs.Cell;
	FAuthoredKnotNetSearch Search(Net, Wires);
	Search.bAbove = Net.bHasTarget && Net.bAllTargetsSelf;
	Search.Step = Search.bAbove ? -Cell : Cell;
	Search.StartY = Search.bAbove ? FMath::FloorToDouble(Net.PinTop / Cell) * Cell
								  : FMath::CeilToDouble(Net.PinBottom / Cell) * Cell;
	Search.Band = FindKnotNetBand(Inputs.Bands, Net.Ends);
	Search.ForeignBoxes = Search.Band != nullptr ? ForeignCommentBoxes(Inputs.Bands, Net.Ends, *Search.Band)
												 : TArray<FBox2D>();
	Search.BestDefects = Inputs.CurrentPositions == ECurrentPositions::Ignore || Search.Band != nullptr
						   ? TNumericLimits<int32>::Max()
						   : CountDefects(Search, FAuthoredKnotPlacement()) + 1;
	Search.bExecNet =
		Wires.ContainsByPredicate([](const FAdapterEdgeRecord* Edge) { return IsExecutionPin(*Edge->OutputPin); });
	return Search;
}

void FAuthoredKnotNetPlacer::TryStraightRow(FAuthoredKnotNetSearch& Search) const
{
	if (Search.Net.TargetCount != 1) { return; }
	FAuthoredKnotPlacement Straight = AtRow(Search.Net, Search.Net.TargetPinY);
	for (TPair<UEdGraphNode*, FVector2D>& Knot : Straight)
	{
		NudgeKnotOffObstacles(Search.Net, Knot.Value);
	}
	OfferRow(Search, Search.Net.TargetPinY, MoveTemp(Straight));
}

void FAuthoredKnotNetPlacer::NudgeKnotOffObstacles(const FAuthoredKnotNet& Net, FVector2D& KnotTopLeft) const
{
	for (int32 Pass = 0; Pass < StraightKnotNudges; ++Pass)
	{
		const FBox2D KnotBox(KnotTopLeft, KnotTopLeft + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
		const TPair<UEdGraphNode*, FBox2D>* Hit = nullptr;
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			if (Obstacle.Value.Intersect(KnotBox)) { Hit = &Obstacle; }
		}
		if (Hit == nullptr) { return; }
		const double Left = Hit->Value.Min.X - RerouteKnotWidth - StraightKnotGap;
		KnotTopLeft.X = Left >= Net.SourcePinX ? Left : Hit->Value.Max.X + StraightKnotGap;
	}
}

void FAuthoredKnotNetPlacer::TryRowsBetweenPins(FAuthoredKnotNetSearch& Search) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	if (!bBetweenRows || Net.TargetCount <= 1 || Net.PinBottom - Net.PinTop <= Cell) { return; }
	const double Clearance = Cell * 0.5;
	const double TopY = FMath::CeilToDouble((Net.PinTop + Clearance) / Cell) * Cell;
	const double BottomY = FMath::FloorToDouble((Net.PinBottom - Clearance) / Cell) * Cell;
	const double FirstY = Search.bAbove ? TopY : BottomY;
	const double StepY = Search.bAbove ? Cell : -Cell;
	for (int32 RowIndex = 0; Search.BestDefects > 0; ++RowIndex)
	{
		const double Y = SteppedRow(FirstY, StepY, RowIndex);
		if (Y < TopY || Y > BottomY) { break; }
		if (NetRowAt(Net, Y, Clearance) == ELaneRow::Taken) { continue; }
		OfferRow(Search, Y, AtRow(Net, Y));
	}
}

void FAuthoredKnotNetPlacer::TryLanes(FAuthoredKnotNetSearch& Search, const double FirstY, const double LaneStepY) const
{
	int32 FreeLanes = 0;
	for (int32 LaneStep = 0; LaneStep < MaximumLaneSteps && FreeLanes < LanesTried && Search.BestDefects > 0; ++LaneStep)
	{
		const double Y = FirstY + LaneStepY * LaneStep;
		if (NetRowAt(Search.Net, Y, Inputs.Cell) == ELaneRow::Taken) { continue; }
		++FreeLanes;
		OfferRow(Search, Y, AtRow(Search.Net, Y));
	}
}

void FAuthoredKnotNetPlacer::TryOtherSide(FAuthoredKnotNetSearch& Search) const
{
	if (!bTryOtherSide || Search.bExecNet || Search.BestDefects <= 0) { return; }
	const double Cell = Inputs.Cell;
	const FAuthoredKnotNet& Net = Search.Net;
	TryLanes(
		Search,
		Search.bAbove ? FMath::CeilToDouble(Net.PinBottom / Cell) * Cell : FMath::FloorToDouble(Net.PinTop / Cell) * Cell,
		-Search.Step
	);
}

void FAuthoredKnotNetPlacer::OfferRow(FAuthoredKnotNetSearch& Search, const double Y, FAuthoredKnotPlacement Placement) const
{
	const int32 Defects = CountDefects(Search, Placement);
	if (Defects >= Search.BestDefects) { return; }
	Search.BestDefects = Defects;
	Search.BestY = Y;
	Search.Best = MoveTemp(Placement);
}

void FAuthoredKnotNetPlacer::KeepInsideCommentBand(FAuthoredKnotNetSearch& Search) const
{
	if (Search.Band == nullptr) { return; }
	if (!Search.BestY.IsSet() || LeavesBand(Search, Search.Best)) { ChooseBandRow(Search); }
	if (Inputs.CurrentPositions == ECurrentPositions::Ignore) { return; }
	const FAuthoredKnotPlacement Current = CurrentPlacement(Search.Net);
	if (!LeavesBand(Search, Current) && CountDefects(Search, Current) <= CountDefects(Search, Search.Best))
	{
		Search.BestY.Reset();
	}
}

void FAuthoredKnotNetPlacer::ChooseBandRow(FAuthoredKnotNetSearch& Search) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	const double Middle = 0.5 * (Net.PinTop + Net.PinBottom);
	TOptional<double> BandY;
	FAuthoredKnotPlacement BandBest;
	int32 BandDefects = TNumericLimits<int32>::Max();
	double BandDistance = TNumericLimits<double>::Max();
	const double FirstY = FMath::CeilToDouble(Search.Band->Top / Cell) * Cell;
	const double LastY = Search.Band->Bottom + ReadabilityEpsilon;
	for (int32 RowIndex = 0; SteppedRow(FirstY, Cell, RowIndex) <= LastY; ++RowIndex)
	{
		const double Y = SteppedRow(FirstY, Cell, RowIndex);
		if (NetLaneAt(Net, Y) == ELaneRow::Taken) { continue; }
		FAuthoredKnotPlacement Row = AtRow(Net, Y);
		if (PlacementInForeignBoxes(Search, Row) == EPointInBoxes::Inside) { continue; }
		const int32 Defects = CountDefects(Search, Row);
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
	Search.BestY = BandY;
	Search.Best = MoveTemp(BandBest);
}

void FAuthoredKnotNetPlacer::KeepOutOfForeignSlices(FAuthoredKnotNetSearch& Search) const
{
	const TArray<FBox2D> SliceForeign = ForeignSliceBoxes(Inputs.SliceBoxes, Search.Net.Ends);
	if (SliceForeign.IsEmpty()) { return; }
	const FAuthoredKnotPlacement Current = CurrentPlacement(Search.Net);
	const FAuthoredKnotPlacement& Kept = Search.BestY.IsSet() ? Search.Best : Current;
	if (EntersSlices(Search, SliceForeign, Kept)) { MoveToContainedRow(Search, SliceForeign, Kept); }
}

void FAuthoredKnotNetPlacer::MoveToContainedRow(
	FAuthoredKnotNetSearch& Search, const TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Kept
) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	const auto TravelAt = [&Net](const double Y) { return FMath::Abs(Y - Net.PinTop) + FMath::Abs(Y - Net.PinBottom); };
	double MaximumTravel = 0.0;
	for (const TPair<UEdGraphNode*, FVector2D>& Knot : Kept)
	{
		MaximumTravel = FMath::Max(MaximumTravel, TravelAt(Knot.Value.Y + RerouteKnotHeight * 0.5) + 2.0 * Cell);
	}
	const int32 KeptDefects = CountDefects(Search, Kept);
	TOptional<double> ContainedY;
	FAuthoredKnotPlacement Contained;
	double ContainedTravel = TNumericLimits<double>::Max();
	for (const bool bAboveSide : { Search.bAbove, !Search.bAbove })
	{
		if (Search.bExecNet && bAboveSide != Search.bAbove) { continue; }
		const double FirstY = bAboveSide ? FMath::FloorToDouble(Net.PinTop / Cell) * Cell
										 : FMath::CeilToDouble(Net.PinBottom / Cell) * Cell;
		for (int32 LaneStep = 0; LaneStep < ContainedRows; ++LaneStep)
		{
			const double Y = FirstY + (bAboveSide ? -Cell : Cell) * LaneStep;
			const double Travel = TravelAt(Y);
			if (Travel > MaximumTravel) { break; }
			if (NetRowAt(Net, Y, Cell) == ELaneRow::Taken) { continue; }
			FAuthoredKnotPlacement Row = AtRow(Net, Y);
			if (LeavesBand(Search, Row) || EntersSlices(Search, SliceForeign, Row) || CountDefects(Search, Row) > KeptDefects)
			{
				continue;
			}
			if (Travel < ContainedTravel)
			{
				ContainedTravel = Travel;
				ContainedY = Y;
				Contained = MoveTemp(Row);
			}
			break;
		}
	}
	if (!ContainedY.IsSet()) { return; }
	Search.BestY = ContainedY;
	Search.Best = MoveTemp(Contained);
}

void FAuthoredKnotNetPlacer::Commit(const FAuthoredKnotNetSearch& Search)
{
	if (!Search.BestY.IsSet()) { return; }
	Lanes.Add(FRerouteLane{ *Search.BestY, Search.Net.Left, Search.Net.Right });
	for (const TPair<UEdGraphNode*, FVector2D>& Placed : Search.Best)
	{
		if (Inputs.CurrentPositions == ECurrentPositions::Ignore
			|| !Inputs.Positions.FindChecked(Placed.Key).Equals(Placed.Value, ReadabilityEpsilon))
		{
			Moved.Add(Placed.Key, Placed.Value);
		}
	}
}

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::AtRow(const FAuthoredKnotNet& Net, const double CentreY) const
{
	FAuthoredKnotPlacement Placement;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		Placement.Add(Knot, FVector2D(Inputs.Positions.FindChecked(Knot).X, CentreY - RerouteKnotHeight * 0.5));
	}
	return Placement;
}

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::CurrentPlacement(const FAuthoredKnotNet& Net) const
{
	FAuthoredKnotPlacement Current;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		Current.Add(Knot, Inputs.Positions.FindChecked(Knot));
	}
	return Current;
}

FVector2D FAuthoredKnotNetPlacer::TopLeftIn(const FAuthoredKnotPlacement& Placement, UEdGraphNode* Node) const
{
	const FVector2D* Placed = Placement.Find(Node);
	return Placed != nullptr ? *Placed : Inputs.Positions.FindChecked(Node);
}

TOptional<FPlacedKnotWire> FAuthoredKnotNetPlacer::PlaceWire(
	const FAdapterEdgeRecord& Edge, const FAuthoredKnotPlacement& Placement
) const
{
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	const FAdapterPinRecord* SourcePin = Inputs.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* TargetPin = Inputs.PinRecords.Find(Edge.InputPin);
	if (SourcePin == nullptr || TargetPin == nullptr || !Inputs.Positions.Contains(Source)
		|| !Inputs.Positions.Contains(Target))
	{
		return {};
	}
	return FPlacedKnotWire{
		Source, Target, TopLeftIn(Placement, Source) + SourcePin->Offset, TopLeftIn(Placement, Target) + TargetPin->Offset
	};
}

ELaneRow FAuthoredKnotNetPlacer::NetLaneAt(const FAuthoredKnotNet& Net, const double Y) const
{ return LaneRowAt(Lanes, Y, FVector2D(Net.Left, Net.Right)); }

ELaneRow FAuthoredKnotNetPlacer::NetRowAt(const FAuthoredKnotNet& Net, const double Y, const double Clearance) const
{
	const FVector2D Span(Net.Left, Net.Right);
	if (RowBesideObstacles(Inputs.Obstacles, Y, Span, Clearance) == ELaneRow::Taken) { return ELaneRow::Taken; }
	return NetLaneAt(Net, Y);
}

EPointInBoxes FAuthoredKnotNetPlacer::PlacementInForeignBoxes(
	const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement
) const
{
	const FVector2D KnotHalf(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	const bool bInside = Algo::AnyOf(
		Placement,
		[&Search, &KnotHalf](const TPair<UEdGraphNode*, FVector2D>& Knot)
		{ return PointInsideAnyBox(Knot.Value + KnotHalf, Search.ForeignBoxes) == EPointInBoxes::Inside; }
	);
	return bInside ? EPointInBoxes::Inside : EPointInBoxes::Outside;
}

bool FAuthoredKnotNetPlacer::LeavesBand(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const
{
	if (Search.Band == nullptr) { return false; }
	for (const TPair<UEdGraphNode*, FVector2D>& Knot : Placement)
	{
		const double CentreY = Knot.Value.Y + RerouteKnotHeight * 0.5;
		if (CentreY < Search.Band->Top - ReadabilityEpsilon || CentreY > Search.Band->Bottom + ReadabilityEpsilon)
		{
			return true;
		}
	}
	return PlacementInForeignBoxes(Search, Placement) == EPointInBoxes::Inside;
}

bool FAuthoredKnotNetPlacer::EntersSlices(
	const FAuthoredKnotNetSearch& Search, const TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Placement
) const
{
	for (const FAdapterEdgeRecord* Edge : Search.Wires)
	{
		const TOptional<FPlacedKnotWire> Placed = PlaceWire(*Edge, Placement);
		if (!Placed.IsSet()) { continue; }
		const FVector2D Wire[] = { Placed->Start, Placed->End };
		if (SliceBoxesContact(Wire, SliceForeign, Inputs.WireCheckShape) == EPolylineBoxContact::EntersInterior)
		{
			return true;
		}
	}
	return false;
}

int32 FAuthoredKnotNetPlacer::CountDefects(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const
{
	return CountKnotsOnObstacles(Search.Net, Placement) + CountOverlappingKnots(Search.Net, Placement)
		 + CountWiresThroughObstacles(Search.Wires, Placement);
}

int32 FAuthoredKnotNetPlacer::CountKnotsOnObstacles(const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement) const
{
	int32 Defects = 0;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		const FVector2D KnotMin = TopLeftIn(Placement, Knot);
		const FBox2D KnotBox(KnotMin, KnotMin + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			Defects += Obstacle.Value.Intersect(KnotBox) ? 1 : 0;
		}
	}
	return Defects;
}

int32 FAuthoredKnotNetPlacer::CountOverlappingKnots(const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement) const
{
	int32 Defects = 0;
	for (int32 First = 0; First < Net.Knots.Num(); ++First)
	{
		for (int32 Second = First + 1; Second < Net.Knots.Num(); ++Second)
		{
			const FVector2D A = TopLeftIn(Placement, Net.Knots[First]);
			const FVector2D B = TopLeftIn(Placement, Net.Knots[Second]);
			if (FMath::Abs(A.X - B.X) < RerouteKnotWidth && FMath::Abs(A.Y - B.Y) < RerouteKnotHeight) { ++Defects; }
		}
	}
	return Defects;
}

int32 FAuthoredKnotNetPlacer::CountWiresThroughObstacles(
	const TArray<const FAdapterEdgeRecord*>& Wires, const FAuthoredKnotPlacement& Placement
) const
{
	int32 Defects = 0;
	for (const FAdapterEdgeRecord* Edge : Wires)
	{
		const TOptional<FPlacedKnotWire> Placed = PlaceWire(*Edge, Placement);
		if (!Placed.IsSet()) { continue; }
		const TArray<FVector2D> Rendered =
			FK2RerouteRouter::BuildCheckPolyline(TArray<FVector2D>{ Placed->Start, Placed->End }, Inputs.WireCheckShape);
		const FBoundedPolyline Checked = MakeBoundedPolyline(Rendered);
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			if (Obstacle.Key == Placed->Source || Obstacle.Key == Placed->Target) { continue; }
			Defects += BoundedPolylineContact(Checked, Obstacle.Value) == EPolylineBoxContact::EntersInterior ? 1 : 0;
		}
	}
	return Defects;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredKnotNets(const FAuthoredKnotNetInputs& Inputs, TArray<FRerouteLane>& Lanes)
{ return FAuthoredKnotNetPlacer(Inputs, Lanes).Place(); }

enum class EFallbackMove : uint8
{
	Kept,
	Moved,
};

enum class EPositionChange : uint8
{
	Unchanged,
	Changed,
};

enum class EGridTracking : uint8
{
	Off,
	Track,
};

enum class EExecutionKnots : uint8
{
	StayAligned,
	Reset,
};

constexpr int32 MaxFallbackDiagnostics = 8;
constexpr int32 MaxListedRerouteRejections = 4;
constexpr int32 MaxImprovingRightSideRejectionDiagnostics = 4;
constexpr int32 MaxRerouteReconciliationPasses = 4;

[[nodiscard]]
EFallbackMove AnyMoved(const EFallbackMove First, const EFallbackMove Second)
{ return First == EFallbackMove::Moved || Second == EFallbackMove::Moved ? EFallbackMove::Moved : EFallbackMove::Kept; }

struct FGroupMoveText
{
	const TCHAR* CoherentMove = TEXT("");
	const TCHAR* MemberMove = TEXT("");
	const TCHAR* BroadMove = TEXT("");
};

constexpr FGroupMoveText RefinementText{
	TEXT("refinement"),
	TEXT("moving its preferred layout group"),
	TEXT("horizontal spacing refinement"),
};

constexpr FGroupMoveText RightSideShiftText{
	TEXT("right-side shift"),
	TEXT("shifting its right-side column group"),
	TEXT("right-side spacing shift"),
};

struct FGroupMove
{
	EReadabilityImprovement Improvement = EReadabilityImprovement::Optional;
	const FGroupMoveText* Text = &RefinementText;
	const UEdGraphNode* RightSideTarget = nullptr;
};

struct FLayeredPositions
{
	const TMap<UEdGraphNode*, FVector2D>* Overlay = nullptr;
	const TMap<UEdGraphNode*, FVector2D>& Base;

	[[nodiscard]]
	const FVector2D* Find(const UEdGraphNode* Node) const
	{
		if (Overlay != nullptr)
		{
			if (const FVector2D* Position = Overlay->Find(Node)) { return Position; }
		}
		return Base.Find(Node);
	}
};

struct FNodePairGap
{
	const FAdapterNodeRecord* Left = nullptr;
	const FAdapterNodeRecord* Right = nullptr;
	double RequiredRightX = 0.0;
};

[[nodiscard]]
bool IsPreferredExecutionEdge(const FAdapterEdgeRecord& Edge)
{ return Edge.bExecution && Edge.bPreferredAlignment && Edge.OutputPin != nullptr && Edge.InputPin != nullptr; }

[[nodiscard]]
bool HasAnyExecutionPin(const UEdGraphNode& Node)
{
	return Node.Pins.ContainsByPredicate([](const UEdGraphPin* Pin) { return Pin != nullptr && IsExecutionPin(*Pin); });
}

[[nodiscard]]
bool IsOneCellForwardStep(const FVector2D& Delta, const double CellSize)
{
	return Delta.X > ReadabilityEpsilon && Delta.X <= CellSize + ReadabilityEpsilon
		&& FMath::Abs(Delta.Y) <= ReadabilityEpsilon;
}

[[nodiscard]]
double ExecutionColumnRight(
	const TConstArrayView<FAdapterNodeRecord> AuthoredNodes,
	const FLayeredPositions& Positions,
	const FVector2D& SourcePosition,
	const double SourceWidth
)
{
	double ColumnRight = SourcePosition.X + SourceWidth;
	for (const FAdapterNodeRecord& ColumnNode : AuthoredNodes)
	{
		const FVector2D* ColumnPosition = Positions.Find(ColumnNode.Node);
		if (ColumnPosition != nullptr && FMath::IsNearlyEqual(ColumnPosition->X, SourcePosition.X, ReadabilityEpsilon))
		{
			ColumnRight = FMath::Max(ColumnRight, ColumnPosition->X + ColumnNode.Size.X);
		}
	}
	return ColumnRight;
}

[[nodiscard]]
double RequiredExecutionTargetX(
	const FReadabilityEvaluationContext& Context, const FAdapterEdgeRecord& Edge, const FVector2D& SourcePosition, const double ColumnRight
)
{
	const double CellSize = Context.Rules.LayoutCellSize;
	double UnsnappedTargetX = ColumnRight + CellSize;
	const FAdapterPinRecord* OutputPin = Context.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = Context.PinRecords.Find(Edge.InputPin);
	if (OutputPin != nullptr && InputPin != nullptr)
	{
		UnsnappedTargetX =
			FMath::Max(UnsnappedTargetX, SourcePosition.X + OutputPin->Offset.X + CellSize - InputPin->Offset.X);
	}
	return FMath::CeilToDouble(UnsnappedTargetX / CellSize) * CellSize;
}

using FFindGlobalRegression = TFunctionRef<FString(const TMap<UEdGraphNode*, FVector2D>&, EHorizontalSpacingGrowth)>;

class FConservativeFallbackBuilder
{
public:
	FConservativeFallbackBuilder(
		const FReadabilityEvaluationContext& InContext,
		TConstArrayView<FAdapterEdgeRecord> InLayoutEdges,
		const TMap<UEdGraphNode*, FVector2D>& InPreferredPositions,
		const TSet<const UEdGraphNode*>& InLockedNodes,
		FFindGlobalRegression InFindGlobalRegression
	);
	FConservativeFallbackBuilder(const FConservativeFallbackBuilder&) = delete;
	FConservativeFallbackBuilder& operator=(const FConservativeFallbackBuilder&) = delete;

	[[nodiscard]]
	FConservativeFallbackResult Build();

private:
	void IndexGraph();
	void IndexEdge(const FAdapterEdgeRecord& Edge);

	[[nodiscard]]
	FString FindMetricGatedRegression(
		const FCandidateReadabilityEvaluation& Trial, EReadabilityImprovement Improvement, EHorizontalSpacingGrowth SpacingGrowth
	) const;
	[[nodiscard]]
	EHorizontalSpacingGrowth SpacingGrowthOf(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions) const;
	[[nodiscard]]
	EFallbackMove TryPosition(UEdGraphNode& Node, FVector2D Position);
	[[nodiscard]]
	EFallbackMove TryGroupPositions(
		TConstArrayView<UEdGraphNode*> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions, EReadabilityImprovement Improvement
	);
	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> ApplyGroupPositions(
		TConstArrayView<UEdGraphNode*> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions
	);
	[[nodiscard]]
	EFallbackMove CommitGroupMove(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions, const FGroupMove& Move);
	void RejectGroupMove(
		const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
		const FGroupMove& Move,
		const FCandidateReadabilityEvaluation& Trial,
		EHorizontalSpacingGrowth SpacingGrowth,
		const FString& Regression
	);
	void ReportImprovingRightSideRejection(
		const UEdGraphNode& Target,
		int32 MovedNodeCount,
		const FCandidateReadabilityEvaluation& Trial,
		EHorizontalSpacingGrowth SpacingGrowth,
		const FString& Regression
	);
	void AcceptGroupMove(
		const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
		const FGroupMove& Move,
		FCandidateReadabilityEvaluation Trial,
		EHorizontalSpacingGrowth SpacingGrowth
	);
	void ReportBroadMove(
		const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
		const FGroupMoveText& Text,
		const FCandidateReadabilityEvaluation& Trial
	);

	[[nodiscard]]
	EFallbackMove TryForwardExecutionShift(const UEdGraphNode& Source, UEdGraphNode& Target, double RequiredTargetX);
	[[nodiscard]]
	TOptional<TSet<const UEdGraphNode*>> CollectExecutionSuffix(const UEdGraphNode& Source, const UEdGraphNode& Target) const;
	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> UnlockedPositionsOf(const TSet<const UEdGraphNode*>& Nodes) const;
	void PropagateExecutionGaps(const TSet<const UEdGraphNode*>& Suffix, TMap<UEdGraphNode*, FVector2D>& Shifted) const;
	[[nodiscard]]
	EPositionChange PropagateExecutionGap(
		const FAdapterEdgeRecord& Edge, const TSet<const UEdGraphNode*>& Suffix, TMap<UEdGraphNode*, FVector2D>& Shifted
	) const;
	void AttachPureProviders(TMap<UEdGraphNode*, FVector2D>& Shifted) const;
	[[nodiscard]]
	EPositionChange AttachPureProvider(
		UEdGraphNode* Node, TMap<const UEdGraphNode*, double>& Translations, TMap<UEdGraphNode*, FVector2D>& Shifted
	) const;
	[[nodiscard]]
	TOptional<double> AgreedConsumerTranslation(
		const UEdGraphNode& Provider, const TMap<const UEdGraphNode*, double>& Translations
	) const;
	[[nodiscard]]
	TSet<const UEdGraphNode*> CollectAffectedKnots(const TMap<UEdGraphNode*, FVector2D>& Shifted) const;
	void AlignAffectedKnots(const TSet<const UEdGraphNode*>& AffectedKnots, TMap<UEdGraphNode*, FVector2D>& Shifted) const;
	[[nodiscard]]
	EFallbackMove TrySuffixShift(
		UEdGraphNode& Target,
		TConstArrayView<UEdGraphNode*> ShiftedNodes,
		const TSet<const UEdGraphNode*>& AffectedKnots,
		TMap<UEdGraphNode*, FVector2D>& Shifted
	);
	void ResetKnotsToCurrent(
		const TSet<const UEdGraphNode*>& AffectedKnots, EExecutionKnots ExecutionKnots, TMap<UEdGraphNode*, FVector2D>& Shifted
	) const;
	[[nodiscard]]
	EFallbackMove AcceptSuffixShift(const UEdGraphNode& Target);
	void RecordSuffixRejection(
		const UEdGraphNode& Target, const FString& AllReroutesRejection, const FString& ExecutionReroutesRejection
	);

	[[nodiscard]]
	EFallbackMove TryRightSideColumnShift(UEdGraphNode& Target, const UEdGraphNode& Anchor, double RequiredTargetX);
	[[nodiscard]]
	TSet<const UEdGraphNode*> ConnectedComponentOf(const UEdGraphNode& Start) const;
	[[nodiscard]]
	bool AnchorBlocksRightSideShift(
		const UEdGraphNode& Anchor, const TSet<const UEdGraphNode*>& Component, double ThresholdColumnX
	) const;
	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> ShiftColumnsRightOf(
		const TSet<const UEdGraphNode*>& Component, double ThresholdColumnX, double ColumnDeltaX
	);
	[[nodiscard]]
	double ColumnXOf(const UEdGraphNode& Node, double X) const;

	void AlignToGridAndExecutionGaps();
	[[nodiscard]]
	EFallbackMove AlignAuthoredPositionsToGrid();
	[[nodiscard]]
	EFallbackMove AlignAuthoredPositionToGrid(const FAdapterNodeRecord& Node);
	[[nodiscard]]
	EFallbackMove WidenExecutionGaps(EGridTracking Tracking);
	[[nodiscard]]
	EFallbackMove WidenExecutionGap(const FAdapterEdgeRecord& Edge);
	[[nodiscard]]
	EFallbackMove ShiftTargetToGap(const UEdGraphNode& Source, UEdGraphNode& Target, FVector2D GapPosition);
	void MarkGridAlignedNodes();

	void BuildMonotonicPreferredPositions();
	void KeepPreferredPositionForward(const FAdapterNodeRecord& Node);
	[[nodiscard]]
	bool HasFullPreferredExecutionGutter(const UEdGraphNode& Target, const FVector2D& TargetPosition) const;
	void AlignPreferredExecutionRows();
	[[nodiscard]]
	EPositionChange AlignPreferredExecutionRow(const FAdapterEdgeRecord& Edge);

	void BuildSemanticGroups();
	void CollectExecutionGroups();
	void AttachDataNodesToGroups();
	[[nodiscard]]
	EPositionChange AttachDataNodeToGroup(const FAdapterNodeRecord& Node);
	[[nodiscard]]
	TOptional<int32> AgreedNeighbourGroup(const UEdGraphNode& Node) const;
	void SortByNodeKey(TArray<UEdGraphNode*>& Nodes) const;
	[[nodiscard]]
	TArray<UEdGraphNode*> SortedNodeKeys(const TMap<UEdGraphNode*, FVector2D>& Positions) const;

	void MovePreferredGroups();
	[[nodiscard]]
	TMap<FString, TArray<UEdGraphNode*>> GroupByPreferredTranslation() const;
	void MoveGroupsToExecutionFixedPoints();
	void MoveGroupToExecutionFixedPoint(const TArray<UEdGraphNode*>& Group);
	[[nodiscard]]
	EPositionChange AlignGroupEdge(
		const FAdapterEdgeRecord& Edge, const TSet<const UEdGraphNode*>& GroupNodes, TMap<UEdGraphNode*, FVector2D>& FixedPointPositions
	) const;
	[[nodiscard]]
	bool IsAlignableGroupEdge(const FAdapterEdgeRecord& Edge, const TSet<const UEdGraphNode*>& GroupNodes) const;

	void ReconcileAuthoredReroutes();
	void WidenGapsUntilStable();
	[[nodiscard]]
	EFallbackMove SnapPositionsToGrid();
	[[nodiscard]]
	EFallbackMove WidenNodePairGaps();
	[[nodiscard]]
	EFallbackMove WidenNodePairGap(const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second);
	[[nodiscard]]
	TOptional<FNodePairGap> FindNodePairGap(const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second) const;
	[[nodiscard]]
	FString AlignAuthoredReroutes();
	void MoveAlignedKnotChains(const TMap<UEdGraphNode*, FVector2D>& Alignments, TConstArrayView<UEdGraphNode*> OrderedKnots);
	void MoveAlignedKnotsOneByOne(const TMap<UEdGraphNode*, FVector2D>& Alignments, TConstArrayView<UEdGraphNode*> OrderedKnots);
	[[nodiscard]]
	FString DescribeKeptRerouteColumns(
		const TMap<UEdGraphNode*, FVector2D>& Alignments, TConstArrayView<UEdGraphNode*> OrderedKnots
	) const;
	[[nodiscard]]
	bool HasMovedSince(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions) const;

	void ReportUnalignedNodes();
	void CountMovedNodes();
	void ReportUnenforcedGaps();
	void ReportUnenforcedGap(const FAdapterEdgeRecord& Edge);

	const FReadabilityEvaluationContext& Context;
	const TConstArrayView<FAdapterEdgeRecord> LayoutEdges;
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions;
	const TSet<const UEdGraphNode*>& LockedNodes;
	const FFindGlobalRegression FindGlobalRegression;
	const int32 MaximumFallbackPasses;

	FConservativeFallbackResult Result;
	FCandidateReadabilityEvaluation Current;
	TMap<const UEdGraphNode*, FString> LastRejectedMoves;
	TMap<const UEdGraphNode*, FString> LastForwardExecutionShiftRejections;
	FString LastRejectedCoherentMove;
	int32 ImprovingRightSideRejectionDiagnosticCount = 0;
	TMap<const UEdGraphNode*, const FAdapterNodeRecord*> NodesByObject;
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ConnectedNodes;
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ExecutionConnectedNodes;
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ExecutionSuccessors;
	TSet<const UEdGraphNode*> GridAlignedNodes;
	TMap<UEdGraphNode*, FVector2D> MonotonicPreferredPositions;
	TArray<TArray<UEdGraphNode*>> PreferredSemanticGroups;
	TMap<const UEdGraphNode*, int32> SemanticGroupByNode;
};

FConservativeFallbackBuilder::FConservativeFallbackBuilder(
	const FReadabilityEvaluationContext& InContext,
	const TConstArrayView<FAdapterEdgeRecord> InLayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& InPreferredPositions,
	const TSet<const UEdGraphNode*>& InLockedNodes,
	const FFindGlobalRegression InFindGlobalRegression
)
	: Context(InContext)
	, LayoutEdges(InLayoutEdges)
	, PreferredPositions(InPreferredPositions)
	, LockedNodes(InLockedNodes)
	, FindGlobalRegression(InFindGlobalRegression)
	, MaximumFallbackPasses(FMath::Max(1, InContext.AuthoredNodes.Num() * 2))
{
}

FConservativeFallbackResult FConservativeFallbackBuilder::Build()
{
	Result.Positions = Context.OriginalPositions;
	Current = EvaluateReadabilityCandidate(Context, Result.Positions, EWirePaths::Current);
	Result.Readability = Current.Metrics;
	if (!Current.Regression.IsEmpty()) { return MoveTemp(Result); }
	IndexGraph();
	AlignToGridAndExecutionGaps();
	BuildMonotonicPreferredPositions();
	BuildSemanticGroups();
	MovePreferredGroups();
	MoveGroupsToExecutionFixedPoints();
	ReconcileAuthoredReroutes();
	ReportUnalignedNodes();
	CountMovedNodes();
	ReportUnenforcedGaps();
	return MoveTemp(Result);
}

void FConservativeFallbackBuilder::IndexGraph()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		NodesByObject.Add(Node.Node, &Node);
	}
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		IndexEdge(Edge);
	}
}

void FConservativeFallbackBuilder::IndexEdge(const FAdapterEdgeRecord& Edge)
{
	const UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
	const UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	if (Source == nullptr || Target == nullptr || !NodesByObject.Contains(Source) || !NodesByObject.Contains(Target))
	{
		return;
	}
	ConnectedNodes.FindOrAdd(Source).AddUnique(Target);
	ConnectedNodes.FindOrAdd(Target).AddUnique(Source);
	if (!Edge.bExecution) { return; }
	ExecutionConnectedNodes.FindOrAdd(Source).AddUnique(Target);
	ExecutionConnectedNodes.FindOrAdd(Target).AddUnique(Source);
	ExecutionSuccessors.FindOrAdd(Source).AddUnique(Target);
}

FString FConservativeFallbackBuilder::FindMetricGatedRegression(
	const FCandidateReadabilityEvaluation& Trial,
	const EReadabilityImprovement Improvement,
	const EHorizontalSpacingGrowth SpacingGrowth
) const
{
	if (!Trial.Regression.IsEmpty()) { return Trial.Regression; }
	if (FString StepRegression = FindMonotonicStepRegression(Current.Metrics, Trial.Metrics, Context.Rules.LayoutCellSize);
		!StepRegression.IsEmpty())
	{
		return StepRegression;
	}
	const bool bBroadGrowth = SpacingGrowth == EHorizontalSpacingGrowth::Broad;
	const bool bImprovementNeeded = Improvement == EReadabilityImprovement::Required || bBroadGrowth;
	if (bImprovementNeeded
		&& !HasMaterialReadabilityImprovement(Current.Metrics, Trial.Metrics, Context.Rules.LayoutCellSize))
	{
		return bBroadGrowth
				 ? FString(TEXT("the broad horizontal spacing expansion would not itself materially improve readability"))
				 : FString(TEXT("it would not materially improve readability"));
	}
	const bool bCumulativeBroadGrowth = Result.bUsedBroadHorizontalSpacingExpansion || bBroadGrowth;
	return FindGlobalRegression(
		Result.Positions, bCumulativeBroadGrowth ? EHorizontalSpacingGrowth::Broad : EHorizontalSpacingGrowth::Limited
	);
}

EHorizontalSpacingGrowth FConservativeFallbackBuilder::SpacingGrowthOf(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions) const
{
	if (PreviousPositions.Num() <= 1) { return EHorizontalSpacingGrowth::Limited; }
	TOptional<double> AgreedHorizontalDelta;
	for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
	{
		const FVector2D Delta = Result.Positions.FindChecked(Previous.Key) - Previous.Value;
		const bool bDisagrees = AgreedHorizontalDelta.IsSet()
							 && !FMath::IsNearlyEqual(AgreedHorizontalDelta.GetValue(), Delta.X, ReadabilityEpsilon);
		if (!IsOneCellForwardStep(Delta, Context.Rules.LayoutCellSize) || bDisagrees)
		{
			return EHorizontalSpacingGrowth::Limited;
		}
		AgreedHorizontalDelta = Delta.X;
	}
	return EHorizontalSpacingGrowth::Broad;
}

EFallbackMove FConservativeFallbackBuilder::TryPosition(UEdGraphNode& Node, const FVector2D Position)
{
	if (LockedNodes.Contains(&Node)) { return EFallbackMove::Kept; }
	FVector2D* Existing = Result.Positions.Find(&Node);
	if (Existing == nullptr || Existing->Equals(Position, ReadabilityEpsilon)) { return EFallbackMove::Kept; }
	const FVector2D Previous = *Existing;
	*Existing = Position;
	FCandidateReadabilityEvaluation Trial = EvaluateReadabilityCandidate(Context, Result.Positions, EWirePaths::Current);
	++Result.EvaluatedStepCount;
	const FString Regression =
		FindMetricGatedRegression(Trial, EReadabilityImprovement::Optional, EHorizontalSpacingGrowth::Limited);
	if (!Regression.IsEmpty())
	{
		++Result.RejectedStepCount;
		Result.bTrialBudgetExhausted |= Trial.Metrics.bWorkBudgetExhausted;
		LastRejectedMoves.Add(
			&Node,
			FString::Printf(
				TEXT("moving '%s' to (%.0f, %.0f) was skipped because %s"), *Node.GetName(), Position.X, Position.Y, *Regression
			)
		);
		*Existing = Previous;
		return EFallbackMove::Kept;
	}
	++Result.AcceptedStepCount;
	LastRejectedMoves.Remove(&Node);
	Current = MoveTemp(Trial);
	Result.Readability = Current.Metrics;
	return EFallbackMove::Moved;
}

EFallbackMove FConservativeFallbackBuilder::TryGroupPositions(
	const TConstArrayView<UEdGraphNode*> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const EReadabilityImprovement Improvement
)
{
	const TMap<UEdGraphNode*, FVector2D> PreviousPositions = ApplyGroupPositions(Nodes, Positions);
	if (PreviousPositions.IsEmpty()) { return EFallbackMove::Kept; }
	return CommitGroupMove(PreviousPositions, FGroupMove{ Improvement, &RefinementText, nullptr });
}

TMap<UEdGraphNode*, FVector2D> FConservativeFallbackBuilder::ApplyGroupPositions(
	const TConstArrayView<UEdGraphNode*> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions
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
	return PreviousPositions;
}

EFallbackMove FConservativeFallbackBuilder::CommitGroupMove(
	const TMap<UEdGraphNode*, FVector2D>& PreviousPositions, const FGroupMove& Move
)
{
	const EHorizontalSpacingGrowth SpacingGrowth = SpacingGrowthOf(PreviousPositions);
	FCandidateReadabilityEvaluation Trial =
		EvaluateReadabilityCandidate(Context, Result.Positions, EWirePaths::Current, SpacingGrowth);
	++Result.EvaluatedStepCount;
	const FString Regression = FindMetricGatedRegression(Trial, Move.Improvement, SpacingGrowth);
	if (!Regression.IsEmpty())
	{
		RejectGroupMove(PreviousPositions, Move, Trial, SpacingGrowth, Regression);
		return EFallbackMove::Kept;
	}
	AcceptGroupMove(PreviousPositions, Move, MoveTemp(Trial), SpacingGrowth);
	return EFallbackMove::Moved;
}

void FConservativeFallbackBuilder::RejectGroupMove(
	const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
	const FGroupMove& Move,
	const FCandidateReadabilityEvaluation& Trial,
	const EHorizontalSpacingGrowth SpacingGrowth,
	const FString& Regression
)
{
	++Result.RejectedStepCount;
	Result.bTrialBudgetExhausted |= Trial.Metrics.bWorkBudgetExhausted;
	if (Move.RightSideTarget != nullptr)
	{
		ReportImprovingRightSideRejection(*Move.RightSideTarget, PreviousPositions.Num(), Trial, SpacingGrowth, Regression);
	}
	LastRejectedCoherentMove = FString::Printf(
		TEXT("a coherent %d-node %s was skipped because %s"), PreviousPositions.Num(), Move.Text->CoherentMove, *Regression
	);
	for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
	{
		Result.Positions.FindChecked(Previous.Key) = Previous.Value;
		LastRejectedMoves.Add(
			Previous.Key, FString::Printf(TEXT("%s was skipped because %s"), Move.Text->MemberMove, *Regression)
		);
	}
}

void FConservativeFallbackBuilder::ReportImprovingRightSideRejection(
	const UEdGraphNode& Target,
	const int32 MovedNodeCount,
	const FCandidateReadabilityEvaluation& Trial,
	const EHorizontalSpacingGrowth SpacingGrowth,
	const FString& Regression
)
{
	const int32 CurrentGaps = Current.Metrics.InsufficientHorizontalNodeGaps.Num();
	const int32 TrialGaps = Trial.Metrics.InsufficientHorizontalNodeGaps.Num();
	const bool bReportLimitReached = ImprovingRightSideRejectionDiagnosticCount >= MaxImprovingRightSideRejectionDiagnostics;
	if (bReportLimitReached || TrialGaps >= CurrentGaps) { return; }
	++ImprovingRightSideRejectionDiagnosticCount;
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT(
				"Rejected an improving %d-node right-side spacing shift for '%s' "
				"(horizontal-gaps=%d->%d, broad=%s) because %s."
			),
			MovedNodeCount,
			*Target.GetName(),
			CurrentGaps,
			TrialGaps,
			SpacingGrowth == EHorizontalSpacingGrowth::Broad ? TEXT("yes") : TEXT("no"),
			*Regression
		)
	);
}

void FConservativeFallbackBuilder::AcceptGroupMove(
	const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
	const FGroupMove& Move,
	FCandidateReadabilityEvaluation Trial,
	const EHorizontalSpacingGrowth SpacingGrowth
)
{
	++Result.AcceptedStepCount;
	const bool bBroadGrowth = SpacingGrowth == EHorizontalSpacingGrowth::Broad;
	Result.bUsedBroadHorizontalSpacingExpansion |= bBroadGrowth;
	if (bBroadGrowth) { ReportBroadMove(PreviousPositions, *Move.Text, Trial); }
	LastRejectedCoherentMove.Reset();
	for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
	{
		LastRejectedMoves.Remove(Previous.Key);
	}
	Current = MoveTemp(Trial);
	Result.Readability = Current.Metrics;
}

void FConservativeFallbackBuilder::ReportBroadMove(
	const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
	const FGroupMoveText& Text,
	const FCandidateReadabilityEvaluation& Trial
)
{
	const TPair<UEdGraphNode*, FVector2D>& FirstMovedNode = *PreviousPositions.CreateConstIterator();
	const double HorizontalDelta = Result.Positions.FindChecked(FirstMovedNode.Key).X - FirstMovedNode.Value.X;
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT(
				"Accepted a %d-node broad %s by %.0f units: horizontal-gaps=%d->%d, "
				"execution-gaps=%d->%d, wire-under-node=%d->%d."
			),
			PreviousPositions.Num(),
			Text.BroadMove,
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

EFallbackMove FConservativeFallbackBuilder::TryForwardExecutionShift(
	const UEdGraphNode& Source, UEdGraphNode& Target, const double RequiredTargetX
)
{
	if (LockedNodes.Contains(&Target)) { return EFallbackMove::Kept; }
	const FVector2D* TargetPosition = Result.Positions.Find(&Target);
	if (TargetPosition == nullptr || TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX)
	{
		return EFallbackMove::Kept;
	}
	const TOptional<TSet<const UEdGraphNode*>> Suffix = CollectExecutionSuffix(Source, Target);
	if (!Suffix.IsSet()) { return EFallbackMove::Kept; }
	TMap<UEdGraphNode*, FVector2D> Shifted = UnlockedPositionsOf(*Suffix);
	FVector2D* ShiftedTargetPosition = Shifted.Find(&Target);
	if (ShiftedTargetPosition == nullptr) { return EFallbackMove::Kept; }
	ShiftedTargetPosition->X = RequiredTargetX;
	PropagateExecutionGaps(*Suffix, Shifted);
	AttachPureProviders(Shifted);
	const TSet<const UEdGraphNode*> AffectedKnots = CollectAffectedKnots(Shifted);
	AlignAffectedKnots(AffectedKnots, Shifted);
	const TArray<UEdGraphNode*> ShiftedNodes = SortedNodeKeys(Shifted);
	return TrySuffixShift(Target, ShiftedNodes, AffectedKnots, Shifted);
}

TOptional<TSet<const UEdGraphNode*>> FConservativeFallbackBuilder::CollectExecutionSuffix(
	const UEdGraphNode& Source, const UEdGraphNode& Target
) const
{
	TSet<const UEdGraphNode*> Suffix;
	TArray<const UEdGraphNode*> Pending{ &Target };
	for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
	{
		const UEdGraphNode* Node = Pending[PendingIndex];
		if (Node == nullptr || Suffix.Contains(Node)) { continue; }
		if (Node == &Source) { return {}; }
		Suffix.Add(Node);
		if (const TArray<const UEdGraphNode*>* Successors = ExecutionSuccessors.Find(Node))
		{
			Pending.Append(*Successors);
		}
	}
	return Suffix;
}

TMap<UEdGraphNode*, FVector2D> FConservativeFallbackBuilder::UnlockedPositionsOf(const TSet<const UEdGraphNode*>& Nodes) const
{
	TMap<UEdGraphNode*, FVector2D> Positions;
	for (const UEdGraphNode* Node : Nodes)
	{
		if (LockedNodes.Contains(Node)) { continue; }
		if (const FVector2D* Position = Result.Positions.Find(Node))
		{
			Positions.Add(const_cast<UEdGraphNode*>(Node), *Position);
		}
	}
	return Positions;
}

void FConservativeFallbackBuilder::PropagateExecutionGaps(
	const TSet<const UEdGraphNode*>& Suffix, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	const int32 MaximumPropagationPasses = FMath::Max(1, Suffix.Num() * 2);
	for (int32 Pass = 0; Pass < MaximumPropagationPasses; ++Pass)
	{
		bool bChangedInPass = false;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			bChangedInPass |= PropagateExecutionGap(Edge, Suffix, Shifted) == EPositionChange::Changed;
		}
		if (!bChangedInPass) { break; }
	}
}

EPositionChange FConservativeFallbackBuilder::PropagateExecutionGap(
	const FAdapterEdgeRecord& Edge, const TSet<const UEdGraphNode*>& Suffix, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	if (!IsPreferredExecutionEdge(Edge)) { return EPositionChange::Unchanged; }
	const UEdGraphNode* EdgeSource = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* EdgeTarget = Edge.InputPin->GetOwningNodeUnchecked();
	if (EdgeSource == nullptr || EdgeTarget == nullptr || EdgeSource->IsA<UK2Node_Knot>()
		|| EdgeTarget->IsA<UK2Node_Knot>() || !Suffix.Contains(EdgeTarget))
	{
		return EPositionChange::Unchanged;
	}
	const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(EdgeSource);
	const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(EdgeTarget);
	const FVector2D* OriginalSourcePosition = Context.OriginalPositions.Find(EdgeSource);
	const FVector2D* OriginalTargetPosition = Context.OriginalPositions.Find(EdgeTarget);
	const FLayeredPositions Positions{ &Shifted, Result.Positions };
	const FVector2D* SourcePosition = Positions.Find(EdgeSource);
	FVector2D* CandidateTargetPosition = Shifted.Find(EdgeTarget);
	if (SourceRecord == nullptr || TargetRecord == nullptr || OriginalSourcePosition == nullptr
		|| OriginalTargetPosition == nullptr || SourcePosition == nullptr || CandidateTargetPosition == nullptr
		|| OriginalTargetPosition->X <= OriginalSourcePosition->X)
	{
		return EPositionChange::Unchanged;
	}
	const double ColumnRight =
		ExecutionColumnRight(Context.AuthoredNodes, Positions, *SourcePosition, (*SourceRecord)->Size.X);
	const double PropagatedTargetX = RequiredExecutionTargetX(Context, Edge, *SourcePosition, ColumnRight);
	if (CandidateTargetPosition->X + ReadabilityEpsilon >= PropagatedTargetX) { return EPositionChange::Unchanged; }
	CandidateTargetPosition->X = PropagatedTargetX;
	return EPositionChange::Changed;
}

void FConservativeFallbackBuilder::AttachPureProviders(TMap<UEdGraphNode*, FVector2D>& Shifted) const
{
	TMap<const UEdGraphNode*, double> Translations;
	for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : Shifted)
	{
		if (const FVector2D* CurrentPosition = Result.Positions.Find(ShiftedPosition.Key))
		{
			Translations.Add(ShiftedPosition.Key, ShiftedPosition.Value.X - CurrentPosition->X);
		}
	}
	for (int32 Pass = 0; Pass < Context.AuthoredNodes.Num(); ++Pass)
	{
		bool bAttachedInPass = false;
		for (const FAdapterNodeRecord& NodeRecord : Context.AuthoredNodes)
		{
			bAttachedInPass |= AttachPureProvider(NodeRecord.Node, Translations, Shifted) == EPositionChange::Changed;
		}
		if (!bAttachedInPass) { break; }
	}
}

EPositionChange FConservativeFallbackBuilder::AttachPureProvider(
	UEdGraphNode* Node, TMap<const UEdGraphNode*, double>& Translations, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	if (Node == nullptr || Node->IsA<UK2Node_Knot>() || Translations.Contains(Node) || HasAnyExecutionPin(*Node))
	{
		return EPositionChange::Unchanged;
	}
	const TOptional<double> Translation = AgreedConsumerTranslation(*Node, Translations);
	const FVector2D* CurrentPosition = Result.Positions.Find(Node);
	if (!Translation.IsSet() || CurrentPosition == nullptr) { return EPositionChange::Unchanged; }
	FVector2D ProviderPosition = *CurrentPosition;
	ProviderPosition.X = FMath::GridSnap(ProviderPosition.X + Translation.GetValue(), Context.Rules.LayoutCellSize);
	const double SnappedTranslation = ProviderPosition.X - CurrentPosition->X;
	if (FMath::IsNearlyZero(SnappedTranslation, ReadabilityEpsilon)) { return EPositionChange::Unchanged; }
	Shifted.Add(Node, ProviderPosition);
	Translations.Add(Node, SnappedTranslation);
	return EPositionChange::Changed;
}

TOptional<double> FConservativeFallbackBuilder::AgreedConsumerTranslation(
	const UEdGraphNode& Provider, const TMap<const UEdGraphNode*, double>& Translations
) const
{
	TOptional<double> AgreedTranslation;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		const UEdGraphNode* EdgeProvider = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
		if (Edge.bExecution || EdgeProvider != &Provider || Edge.InputPin == nullptr) { continue; }
		const double* ConsumerTranslation = Translations.Find(Edge.InputPin->GetOwningNodeUnchecked());
		if (ConsumerTranslation == nullptr) { return {}; }
		if (!AgreedTranslation.IsSet()) { AgreedTranslation = *ConsumerTranslation; }
		else if (!FMath::IsNearlyEqual(AgreedTranslation.GetValue(), *ConsumerTranslation, ReadabilityEpsilon))
		{
			return {};
		}
	}
	if (!AgreedTranslation.IsSet() || FMath::IsNearlyZero(AgreedTranslation.GetValue(), ReadabilityEpsilon))
	{
		return {};
	}
	return AgreedTranslation;
}

TSet<const UEdGraphNode*> FConservativeFallbackBuilder::CollectAffectedKnots(const TMap<UEdGraphNode*, FVector2D>& Shifted) const
{
	TSet<const UEdGraphNode*> AffectedKnots;
	TArray<const UEdGraphNode*> Pending;
	for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : Shifted)
	{
		Pending.Add(ShiftedPosition.Key);
	}
	for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
	{
		const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(Pending[PendingIndex]);
		if (Neighbours == nullptr) { continue; }
		for (const UEdGraphNode* Neighbour : *Neighbours)
		{
			if (Neighbour == nullptr || !Neighbour->IsA<UK2Node_Knot>() || AffectedKnots.Contains(Neighbour))
			{
				continue;
			}
			AffectedKnots.Add(Neighbour);
			Pending.Add(Neighbour);
		}
	}
	return AffectedKnots;
}

void FConservativeFallbackBuilder::AlignAffectedKnots(
	const TSet<const UEdGraphNode*>& AffectedKnots, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	TMap<UEdGraphNode*, FVector2D> CandidatePositions = Result.Positions;
	for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : Shifted)
	{
		CandidatePositions.FindOrAdd(ShiftedPosition.Key) = ShiftedPosition.Value;
	}
	const TMap<UEdGraphNode*, FVector2D> RerouteAlignments =
		BuildAuthoredRerouteColumnAlignments(Context.AuthoredNodes, LayoutEdges, Context.PinRecords, CandidatePositions);
	for (const UEdGraphNode* Knot : AffectedKnots)
	{
		if (const FVector2D* Alignment = RerouteAlignments.Find(Knot))
		{
			Shifted.FindOrAdd(const_cast<UEdGraphNode*>(Knot)) = *Alignment;
		}
	}
}

EFallbackMove FConservativeFallbackBuilder::TrySuffixShift(
	UEdGraphNode& Target,
	const TConstArrayView<UEdGraphNode*> ShiftedNodes,
	const TSet<const UEdGraphNode*>& AffectedKnots,
	TMap<UEdGraphNode*, FVector2D>& Shifted
)
{
	if (TryGroupPositions(ShiftedNodes, Shifted, EReadabilityImprovement::Optional) == EFallbackMove::Moved)
	{
		return AcceptSuffixShift(Target);
	}
	const FString AllReroutesRejection = LastRejectedMoves.FindRef(&Target);
	ResetKnotsToCurrent(AffectedKnots, EExecutionKnots::StayAligned, Shifted);
	if (TryGroupPositions(ShiftedNodes, Shifted, EReadabilityImprovement::Optional) == EFallbackMove::Moved)
	{
		return AcceptSuffixShift(Target);
	}
	const FString ExecutionReroutesRejection = LastRejectedMoves.FindRef(&Target);
	ResetKnotsToCurrent(AffectedKnots, EExecutionKnots::Reset, Shifted);
	if (TryGroupPositions(ShiftedNodes, Shifted, EReadabilityImprovement::Optional) == EFallbackMove::Moved)
	{
		return AcceptSuffixShift(Target);
	}
	RecordSuffixRejection(Target, AllReroutesRejection, ExecutionReroutesRejection);
	return EFallbackMove::Kept;
}

void FConservativeFallbackBuilder::ResetKnotsToCurrent(
	const TSet<const UEdGraphNode*>& AffectedKnots, const EExecutionKnots ExecutionKnots, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	for (const UEdGraphNode* Knot : AffectedKnots)
	{
		const UK2Node_Knot* TypedKnot = Cast<UK2Node_Knot>(Knot);
		const bool bExecutionKnot = TypedKnot != nullptr && TypedKnot->GetInputPin() != nullptr
								 && IsExecutionPin(*TypedKnot->GetInputPin());
		if (bExecutionKnot && ExecutionKnots == EExecutionKnots::StayAligned) { continue; }
		if (const FVector2D* CurrentPosition = Result.Positions.Find(Knot))
		{
			Shifted.FindOrAdd(const_cast<UEdGraphNode*>(Knot)) = *CurrentPosition;
		}
	}
}

EFallbackMove FConservativeFallbackBuilder::AcceptSuffixShift(const UEdGraphNode& Target)
{
	LastForwardExecutionShiftRejections.Remove(&Target);
	return EFallbackMove::Moved;
}

void FConservativeFallbackBuilder::RecordSuffixRejection(
	const UEdGraphNode& Target, const FString& AllReroutesRejection, const FString& ExecutionReroutesRejection
)
{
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
}

EFallbackMove FConservativeFallbackBuilder::TryRightSideColumnShift(
	UEdGraphNode& Target, const UEdGraphNode& Anchor, const double RequiredTargetX
)
{
	if (LockedNodes.Contains(&Target)) { return EFallbackMove::Kept; }
	const FVector2D* TargetPosition = Result.Positions.Find(&Target);
	if (TargetPosition == nullptr || TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX)
	{
		return EFallbackMove::Kept;
	}
	const double ThresholdColumnX = FMath::GridSnap(TargetPosition->X, Context.Rules.LayoutCellSize);
	const TSet<const UEdGraphNode*> Component = ConnectedComponentOf(Target);
	if (AnchorBlocksRightSideShift(Anchor, Component, ThresholdColumnX)) { return EFallbackMove::Kept; }
	const TMap<UEdGraphNode*, FVector2D> PreviousPositions =
		ShiftColumnsRightOf(Component, ThresholdColumnX, RequiredTargetX - ThresholdColumnX);
	if (PreviousPositions.IsEmpty()) { return EFallbackMove::Kept; }
	return CommitGroupMove(PreviousPositions, FGroupMove{ EReadabilityImprovement::Optional, &RightSideShiftText, &Target });
}

TSet<const UEdGraphNode*> FConservativeFallbackBuilder::ConnectedComponentOf(const UEdGraphNode& Start) const
{
	TSet<const UEdGraphNode*> Component;
	TArray<const UEdGraphNode*> Pending{ &Start };
	for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
	{
		const UEdGraphNode* Node = Pending[PendingIndex];
		if (Node == nullptr || Component.Contains(Node)) { continue; }
		Component.Add(Node);
		if (const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(Node)) { Pending.Append(*Neighbours); }
	}
	return Component;
}

bool FConservativeFallbackBuilder::AnchorBlocksRightSideShift(
	const UEdGraphNode& Anchor, const TSet<const UEdGraphNode*>& Component, const double ThresholdColumnX
) const
{
	const FVector2D* AnchorPosition = Result.Positions.Find(&Anchor);
	return AnchorPosition != nullptr && Component.Contains(&Anchor) && !LockedNodes.Contains(&Anchor)
		&& ColumnXOf(Anchor, AnchorPosition->X) + ReadabilityEpsilon >= ThresholdColumnX;
}

TMap<UEdGraphNode*, FVector2D> FConservativeFallbackBuilder::ShiftColumnsRightOf(
	const TSet<const UEdGraphNode*>& Component, const double ThresholdColumnX, const double ColumnDeltaX
)
{
	TMap<UEdGraphNode*, FVector2D> PreviousPositions;
	for (const UEdGraphNode* ComponentNode : Component)
	{
		if (LockedNodes.Contains(ComponentNode)) { continue; }
		UEdGraphNode* Node = const_cast<UEdGraphNode*>(ComponentNode);
		FVector2D* Position = Result.Positions.Find(Node);
		if (Position == nullptr) { continue; }
		const double NodeColumnX = ColumnXOf(*Node, Position->X);
		if (NodeColumnX + ReadabilityEpsilon < ThresholdColumnX) { continue; }
		PreviousPositions.Add(Node, *Position);
		Position->X = NodeColumnX + ColumnDeltaX;
	}
	return PreviousPositions;
}

double FConservativeFallbackBuilder::ColumnXOf(const UEdGraphNode& Node, const double X) const
{ return Node.IsA<UK2Node_Knot>() ? X : FMath::GridSnap(X, Context.Rules.LayoutCellSize); }

void FConservativeFallbackBuilder::AlignToGridAndExecutionGaps()
{
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		const EFallbackMove GridMove = AlignAuthoredPositionsToGrid();
		const EFallbackMove GapMove = WidenExecutionGaps(EGridTracking::Track);
		if (AnyMoved(GridMove, GapMove) == EFallbackMove::Kept) { break; }
	}
}

EFallbackMove FConservativeFallbackBuilder::AlignAuthoredPositionsToGrid()
{
	EFallbackMove Any = EFallbackMove::Kept;
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		Any = AnyMoved(Any, AlignAuthoredPositionToGrid(Node));
	}
	return Any;
}

EFallbackMove FConservativeFallbackBuilder::AlignAuthoredPositionToGrid(const FAdapterNodeRecord& Node)
{
	if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || GridAlignedNodes.Contains(Node.Node))
	{
		return EFallbackMove::Kept;
	}
	const FVector2D GridPosition(
		FMath::GridSnap(Node.OriginalPosition.X, Context.Rules.LayoutCellSize), Node.OriginalPosition.Y
	);
	const FVector2D* CurrentPosition = Result.Positions.Find(Node.Node);
	if (CurrentPosition != nullptr && CurrentPosition->Equals(GridPosition, ReadabilityEpsilon))
	{
		GridAlignedNodes.Add(Node.Node);
		return EFallbackMove::Kept;
	}
	if (TryPosition(*Node.Node, GridPosition) == EFallbackMove::Kept) { return EFallbackMove::Kept; }
	GridAlignedNodes.Add(Node.Node);
	return EFallbackMove::Moved;
}

EFallbackMove FConservativeFallbackBuilder::WidenExecutionGaps(const EGridTracking Tracking)
{
	EFallbackMove Any = EFallbackMove::Kept;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		const EFallbackMove EdgeMove = WidenExecutionGap(Edge);
		if (EdgeMove == EFallbackMove::Moved && Tracking == EGridTracking::Track) { MarkGridAlignedNodes(); }
		Any = AnyMoved(Any, EdgeMove);
	}
	return Any;
}

EFallbackMove FConservativeFallbackBuilder::WidenExecutionGap(const FAdapterEdgeRecord& Edge)
{
	if (!IsPreferredExecutionEdge(Edge)) { return EFallbackMove::Kept; }
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	if (Source == nullptr || Target == nullptr || Source->IsA<UK2Node_Knot>() || Target->IsA<UK2Node_Knot>())
	{
		return EFallbackMove::Kept;
	}
	const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
	const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(Target);
	const FVector2D* SourcePosition = Result.Positions.Find(Source);
	const FVector2D* TargetPosition = Result.Positions.Find(Target);
	if (SourceRecord == nullptr || TargetRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr
		|| (*TargetRecord)->OriginalPosition.X <= (*SourceRecord)->OriginalPosition.X)
	{
		return EFallbackMove::Kept;
	}
	const double ColumnRight = ExecutionColumnRight(
		Context.AuthoredNodes, FLayeredPositions{ nullptr, Result.Positions }, *SourcePosition, (*SourceRecord)->Size.X
	);
	const double RequiredTargetX = RequiredExecutionTargetX(Context, Edge, *SourcePosition, ColumnRight);
	const FAdapterPinRecord* OutputPin = Context.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = Context.PinRecords.Find(Edge.InputPin);
	if (OutputPin != nullptr && InputPin != nullptr)
	{
		const double StraightExecutionY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
		const FVector2D StraightPosition(FMath::Max(TargetPosition->X, RequiredTargetX), StraightExecutionY);
		if (TryPosition(*Target, StraightPosition) == EFallbackMove::Moved) { return EFallbackMove::Moved; }
	}
	if (TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX) { return EFallbackMove::Kept; }
	return ShiftTargetToGap(*Source, *Target, FVector2D(RequiredTargetX, TargetPosition->Y));
}

EFallbackMove FConservativeFallbackBuilder::ShiftTargetToGap(
	const UEdGraphNode& Source, UEdGraphNode& Target, const FVector2D GapPosition
)
{
	if (TryPosition(Target, GapPosition) == EFallbackMove::Moved) { return EFallbackMove::Moved; }
	if (TryForwardExecutionShift(Source, Target, GapPosition.X) == EFallbackMove::Moved)
	{
		return EFallbackMove::Moved;
	}
	return TryRightSideColumnShift(Target, Source, GapPosition.X);
}

void FConservativeFallbackBuilder::MarkGridAlignedNodes()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		if (Node.Node != nullptr && !Node.Node->IsA<UK2Node_Knot>() && Position != nullptr
			&& FMath::IsNearlyZero(FMath::Fmod(Position->X, Context.Rules.LayoutCellSize), ReadabilityEpsilon))
		{
			GridAlignedNodes.Add(Node.Node);
		}
	}
}

void FConservativeFallbackBuilder::BuildMonotonicPreferredPositions()
{
	MonotonicPreferredPositions = PreferredPositions;
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		KeepPreferredPositionForward(Node);
	}
	AlignPreferredExecutionRows();
}

void FConservativeFallbackBuilder::KeepPreferredPositionForward(const FAdapterNodeRecord& Node)
{
	FVector2D* PreferredPosition = MonotonicPreferredPositions.Find(Node.Node);
	const FVector2D* CurrentPosition = Result.Positions.Find(Node.Node);
	if (Node.Node == nullptr || PreferredPosition == nullptr || CurrentPosition == nullptr) { return; }
	if (LockedNodes.Contains(Node.Node))
	{
		*PreferredPosition = *CurrentPosition;
		return;
	}
	const bool bExecutionRoot = ClassifyExecutionRoot(*Node.Node) == EExecutionRootKind::Root;
	PreferredPosition->X = bExecutionRoot || HasFullPreferredExecutionGutter(*Node.Node, *CurrentPosition)
							 ? CurrentPosition->X
							 : FMath::Max(PreferredPosition->X, CurrentPosition->X);
	if (bExecutionRoot) { PreferredPosition->Y = CurrentPosition->Y; }
}

bool FConservativeFallbackBuilder::HasFullPreferredExecutionGutter(const UEdGraphNode& Target, const FVector2D& TargetPosition) const
{
	bool bHasPreferredIncomingEdge = false;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		if (!IsPreferredExecutionEdge(Edge) || Edge.InputPin->GetOwningNodeUnchecked() != &Target) { continue; }
		const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
		const FVector2D* SourcePosition = Result.Positions.Find(Source);
		if (Source == nullptr || Source->IsA<UK2Node_Knot>() || SourceRecord == nullptr || SourcePosition == nullptr)
		{
			continue;
		}
		bHasPreferredIncomingEdge = true;
		const double ColumnRight = ExecutionColumnRight(
			Context.AuthoredNodes,
			FLayeredPositions{ nullptr, Result.Positions },
			*SourcePosition,
			(*SourceRecord)->Size.X
		);
		const double RequiredTargetX = RequiredExecutionTargetX(Context, Edge, *SourcePosition, ColumnRight);
		if (TargetPosition.X + ReadabilityEpsilon < RequiredTargetX) { return false; }
	}
	return bHasPreferredIncomingEdge;
}

void FConservativeFallbackBuilder::AlignPreferredExecutionRows()
{
	for (int32 Pass = 0; Pass < Context.AuthoredNodes.Num(); ++Pass)
	{
		bool bAlignedInPass = false;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			bAlignedInPass |= AlignPreferredExecutionRow(Edge) == EPositionChange::Changed;
		}
		if (!bAlignedInPass) { break; }
	}
}

EPositionChange FConservativeFallbackBuilder::AlignPreferredExecutionRow(const FAdapterEdgeRecord& Edge)
{
	if (!IsPreferredExecutionEdge(Edge)) { return EPositionChange::Unchanged; }
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	if (LockedNodes.Contains(Target)) { return EPositionChange::Unchanged; }
	const FVector2D* SourcePosition = MonotonicPreferredPositions.Find(Source);
	FVector2D* TargetPosition = MonotonicPreferredPositions.Find(Target);
	const FAdapterPinRecord* OutputPin = Context.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = Context.PinRecords.Find(Edge.InputPin);
	if (SourcePosition == nullptr || TargetPosition == nullptr || OutputPin == nullptr || InputPin == nullptr)
	{
		return EPositionChange::Unchanged;
	}
	const double AlignedTargetY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
	if (FMath::IsNearlyEqual(TargetPosition->Y, AlignedTargetY, ReadabilityEpsilon))
	{
		return EPositionChange::Unchanged;
	}
	TargetPosition->Y = AlignedTargetY;
	return EPositionChange::Changed;
}

void FConservativeFallbackBuilder::BuildSemanticGroups()
{
	CollectExecutionGroups();
	AttachDataNodesToGroups();
	for (TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
	{
		SortByNodeKey(Group);
	}
}

void FConservativeFallbackBuilder::CollectExecutionGroups()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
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
}

void FConservativeFallbackBuilder::AttachDataNodesToGroups()
{
	for (int32 Pass = 0; Pass < Context.AuthoredNodes.Num(); ++Pass)
	{
		bool bAssignedInPass = false;
		for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
		{
			bAssignedInPass |= AttachDataNodeToGroup(Node) == EPositionChange::Changed;
		}
		if (!bAssignedInPass) { break; }
	}
}

EPositionChange FConservativeFallbackBuilder::AttachDataNodeToGroup(const FAdapterNodeRecord& Node)
{
	if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || SemanticGroupByNode.Contains(Node.Node)
		|| HasAnyExecutionPin(*Node.Node))
	{
		return EPositionChange::Unchanged;
	}
	const TOptional<int32> Group = AgreedNeighbourGroup(*Node.Node);
	if (!Group.IsSet()) { return EPositionChange::Unchanged; }
	SemanticGroupByNode.Add(Node.Node, Group.GetValue());
	PreferredSemanticGroups[Group.GetValue()].Add(Node.Node);
	return EPositionChange::Changed;
}

TOptional<int32> FConservativeFallbackBuilder::AgreedNeighbourGroup(const UEdGraphNode& Node) const
{
	const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(&Node);
	if (Neighbours == nullptr) { return {}; }
	TOptional<int32> AgreedGroup;
	for (const UEdGraphNode* Neighbour : *Neighbours)
	{
		const int32* NeighbourGroup = SemanticGroupByNode.Find(Neighbour);
		if (NeighbourGroup == nullptr) { continue; }
		if (!AgreedGroup.IsSet()) { AgreedGroup = *NeighbourGroup; }
		else if (AgreedGroup.GetValue() != *NeighbourGroup) { return {}; }
	}
	return AgreedGroup;
}

void FConservativeFallbackBuilder::SortByNodeKey(TArray<UEdGraphNode*>& Nodes) const
{
	Nodes.Sort(
		[this](const UEdGraphNode& Left, const UEdGraphNode& Right)
		{
			const FAdapterNodeRecord* const* LeftRecord = NodesByObject.Find(&Left);
			const FAdapterNodeRecord* const* RightRecord = NodesByObject.Find(&Right);
			return LeftRecord != nullptr && RightRecord != nullptr ? (*LeftRecord)->Key < (*RightRecord)->Key
																   : Left.GetName() < Right.GetName();
		}
	);
}

TArray<UEdGraphNode*> FConservativeFallbackBuilder::SortedNodeKeys(const TMap<UEdGraphNode*, FVector2D>& Positions) const
{
	TArray<UEdGraphNode*> Nodes;
	Positions.GetKeys(Nodes);
	SortByNodeKey(Nodes);
	return Nodes;
}

void FConservativeFallbackBuilder::MovePreferredGroups()
{
	const TMap<FString, TArray<UEdGraphNode*>> TranslationGroups = GroupByPreferredTranslation();
	TArray<FString> TranslationKeys;
	TranslationGroups.GetKeys(TranslationKeys);
	TranslationKeys.Sort();
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		EFallbackMove Any = EFallbackMove::Kept;
		for (const TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
		{
			if (Group.Num() <= 1) { continue; }
			Any = AnyMoved(Any, TryGroupPositions(Group, MonotonicPreferredPositions, EReadabilityImprovement::Required));
		}
		for (const FString& TranslationKey : TranslationKeys)
		{
			const TArray<UEdGraphNode*>& Group = TranslationGroups.FindChecked(TranslationKey);
			if (Group.Num() <= 1) { continue; }
			Any = AnyMoved(Any, TryGroupPositions(Group, MonotonicPreferredPositions, EReadabilityImprovement::Required));
		}
		if (Any == EFallbackMove::Kept) { break; }
	}
}

TMap<FString, TArray<UEdGraphNode*>> FConservativeFallbackBuilder::GroupByPreferredTranslation() const
{
	TMap<FString, TArray<UEdGraphNode*>> TranslationGroups;
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		const FVector2D* PreferredPosition = MonotonicPreferredPositions.Find(Node.Node);
		if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || PreferredPosition == nullptr) { continue; }
		const FVector2D Delta = *PreferredPosition - Node.OriginalPosition;
		const FString TranslationKey =
			FString::Printf(TEXT("%d:%d"), FMath::RoundToInt(Delta.X), FMath::RoundToInt(Delta.Y));
		TranslationGroups.FindOrAdd(TranslationKey).Add(Node.Node);
	}
	return TranslationGroups;
}

void FConservativeFallbackBuilder::MoveGroupsToExecutionFixedPoints()
{
	for (const TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
	{
		if (Group.Num() > 1) { MoveGroupToExecutionFixedPoint(Group); }
	}
}

void FConservativeFallbackBuilder::MoveGroupToExecutionFixedPoint(const TArray<UEdGraphNode*>& Group)
{
	TSet<const UEdGraphNode*> GroupNodes;
	TMap<UEdGraphNode*, FVector2D> FixedPointPositions;
	for (UEdGraphNode* Node : Group)
	{
		const FVector2D* Position = Result.Positions.Find(Node);
		if (Node == nullptr || Position == nullptr) { continue; }
		GroupNodes.Add(Node);
		FixedPointPositions.Add(Node, *Position);
	}
	bool bChanged = false;
	for (int32 Pass = 0; Pass < Group.Num(); ++Pass)
	{
		bool bChangedInPass = false;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			bChangedInPass |= AlignGroupEdge(Edge, GroupNodes, FixedPointPositions) == EPositionChange::Changed;
		}
		bChanged |= bChangedInPass;
		if (!bChangedInPass) { break; }
	}
	if (bChanged) { (void)TryGroupPositions(Group, FixedPointPositions, EReadabilityImprovement::Required); }
}

EPositionChange FConservativeFallbackBuilder::AlignGroupEdge(
	const FAdapterEdgeRecord& Edge, const TSet<const UEdGraphNode*>& GroupNodes, TMap<UEdGraphNode*, FVector2D>& FixedPointPositions
) const
{
	if (!IsAlignableGroupEdge(Edge, GroupNodes)) { return EPositionChange::Unchanged; }
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
	const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(Target);
	FVector2D* SourcePosition = FixedPointPositions.Find(Source);
	FVector2D* TargetPosition = FixedPointPositions.Find(Target);
	const FAdapterPinRecord* OutputPin = Context.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = Context.PinRecords.Find(Edge.InputPin);
	if (SourceRecord == nullptr || TargetRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr
		|| OutputPin == nullptr || InputPin == nullptr
		|| (*TargetRecord)->OriginalPosition.X <= (*SourceRecord)->OriginalPosition.X)
	{
		return EPositionChange::Unchanged;
	}
	const double ColumnRight = ExecutionColumnRight(
		Context.AuthoredNodes,
		FLayeredPositions{ &FixedPointPositions, Result.Positions },
		*SourcePosition,
		(*SourceRecord)->Size.X
	);
	const double RequiredTargetX = RequiredExecutionTargetX(Context, Edge, *SourcePosition, ColumnRight);
	const double AlignedTargetY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
	const bool bGapIsFull = TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX;
	const bool bRowIsAligned = FMath::IsNearlyEqual(TargetPosition->Y, AlignedTargetY, ReadabilityEpsilon);
	if (bGapIsFull && bRowIsAligned) { return EPositionChange::Unchanged; }
	TargetPosition->X = FMath::Max(TargetPosition->X, RequiredTargetX);
	TargetPosition->Y = AlignedTargetY;
	return EPositionChange::Changed;
}

bool FConservativeFallbackBuilder::IsAlignableGroupEdge(
	const FAdapterEdgeRecord& Edge, const TSet<const UEdGraphNode*>& GroupNodes
) const
{
	if (!IsPreferredExecutionEdge(Edge)) { return false; }
	const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	return GroupNodes.Contains(Source) && GroupNodes.Contains(Target) && !Source->IsA<UK2Node_Knot>()
		&& !Target->IsA<UK2Node_Knot>() && !LockedNodes.Contains(Target);
}

void FConservativeFallbackBuilder::ReconcileAuthoredReroutes()
{
	FString DeferredRerouteRejectionDiagnostic;
	for (int32 ReconciliationPass = 0; ReconciliationPass < MaxRerouteReconciliationPasses; ++ReconciliationPass)
	{
		const TMap<UEdGraphNode*, FVector2D> PositionsBeforeReconciliation = Result.Positions;
		WidenGapsUntilStable();
		DeferredRerouteRejectionDiagnostic = AlignAuthoredReroutes();
		if (!HasMovedSince(PositionsBeforeReconciliation)) { break; }
	}
	if (!DeferredRerouteRejectionDiagnostic.IsEmpty())
	{
		Result.Diagnostics.Add(MoveTemp(DeferredRerouteRejectionDiagnostic));
	}
	if (!LastRejectedCoherentMove.IsEmpty()) { Result.Diagnostics.Add(LastRejectedCoherentMove + TEXT(".")); }
}

void FConservativeFallbackBuilder::WidenGapsUntilStable()
{
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		const EFallbackMove GridMove = SnapPositionsToGrid();
		const EFallbackMove PairMove = WidenNodePairGaps();
		const EFallbackMove GapMove = WidenExecutionGaps(EGridTracking::Off);
		if (AnyMoved(AnyMoved(GridMove, PairMove), GapMove) == EFallbackMove::Kept) { break; }
	}
}

EFallbackMove FConservativeFallbackBuilder::SnapPositionsToGrid()
{
	EFallbackMove Any = EFallbackMove::Kept;
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>()) { continue; }
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		if (Position == nullptr) { continue; }
		const FVector2D GridPosition(FMath::GridSnap(Position->X, Context.Rules.LayoutCellSize), Position->Y);
		Any = AnyMoved(Any, TryPosition(*Node.Node, GridPosition));
	}
	return Any;
}

EFallbackMove FConservativeFallbackBuilder::WidenNodePairGaps()
{
	EFallbackMove Any = EFallbackMove::Kept;
	const TConstArrayView<FAdapterNodeRecord> Nodes = Context.AuthoredNodes;
	for (int32 FirstIndex = 0; FirstIndex < Nodes.Num(); ++FirstIndex)
	{
		if (Nodes[FirstIndex].Node == nullptr || Nodes[FirstIndex].Node->IsA<UK2Node_Knot>()) { continue; }
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Nodes.Num(); ++SecondIndex)
		{
			Any = AnyMoved(Any, WidenNodePairGap(Nodes[FirstIndex], Nodes[SecondIndex]));
		}
	}
	return Any;
}

EFallbackMove FConservativeFallbackBuilder::WidenNodePairGap(const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second)
{
	const TOptional<FNodePairGap> Gap = FindNodePairGap(First, Second);
	if (!Gap.IsSet()) { return EFallbackMove::Kept; }
	if (TryRightSideColumnShift(*Gap->Right->Node, *Gap->Left->Node, Gap->RequiredRightX) == EFallbackMove::Moved)
	{
		return EFallbackMove::Moved;
	}
	const FVector2D& RightPosition = Result.Positions.FindChecked(Gap->Right->Node);
	return TryPosition(*Gap->Right->Node, FVector2D(Gap->RequiredRightX, RightPosition.Y));
}

struct FHorizontalPair
{
	const FAdapterNodeRecord* Left = nullptr;
	const FAdapterNodeRecord* Right = nullptr;
	FVector2D LeftPosition;
	FVector2D RightPosition;
};

[[nodiscard]]
TOptional<FHorizontalPair> HorizontallyOrdered(
	const FAdapterNodeRecord& First, const FVector2D& FirstPosition, const FAdapterNodeRecord& Second, const FVector2D& SecondPosition
)
{
	if (FirstPosition.X + First.Size.X <= SecondPosition.X + ReadabilityEpsilon)
	{
		return FHorizontalPair{ &First, &Second, FirstPosition, SecondPosition };
	}
	if (SecondPosition.X + Second.Size.X <= FirstPosition.X + ReadabilityEpsilon)
	{
		return FHorizontalPair{ &Second, &First, SecondPosition, FirstPosition };
	}
	return {};
}

[[nodiscard]]
TOptional<FNodePairGap> GapToWiden(const FHorizontalPair& Pair, const double CellSize)
{
	const double LeftEdge = Pair.LeftPosition.X + Pair.Left->Size.X;
	if (Pair.RightPosition.X - LeftEdge >= CellSize - ReadabilityEpsilon) { return {}; }
	const double RequiredRightX = FMath::CeilToDouble((LeftEdge + CellSize) / CellSize) * CellSize;
	if (Pair.RightPosition.X + ReadabilityEpsilon >= RequiredRightX) { return {}; }
	return FNodePairGap{ Pair.Left, Pair.Right, RequiredRightX };
}

TOptional<FNodePairGap> FConservativeFallbackBuilder::FindNodePairGap(
	const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second
) const
{
	if (Second.Node == nullptr || Second.Node->IsA<UK2Node_Knot>()) { return {}; }
	const FVector2D* FirstPosition = Result.Positions.Find(First.Node);
	const FVector2D* SecondPosition = Result.Positions.Find(Second.Node);
	if (FirstPosition == nullptr || SecondPosition == nullptr) { return {}; }
	if (!VerticalRangesOverlap(MakeNodeBox(*FirstPosition, First.Size), MakeNodeBox(*SecondPosition, Second.Size)))
	{
		return {};
	}
	const TOptional<FHorizontalPair> Pair = HorizontallyOrdered(First, *FirstPosition, Second, *SecondPosition);
	if (!Pair.IsSet()) { return {}; }
	return GapToWiden(*Pair, Context.Rules.LayoutCellSize);
}

FString FConservativeFallbackBuilder::AlignAuthoredReroutes()
{
	const TMap<UEdGraphNode*, FVector2D> Alignments =
		BuildAuthoredRerouteColumnAlignments(Context.AuthoredNodes, LayoutEdges, Context.PinRecords, Result.Positions);
	if (Alignments.IsEmpty()) { return FString(); }
	const TArray<UEdGraphNode*> OrderedKnots = SortedNodeKeys(Alignments);
	MoveAlignedKnotChains(Alignments, OrderedKnots);
	MoveAlignedKnotsOneByOne(Alignments, OrderedKnots);
	return DescribeKeptRerouteColumns(Alignments, OrderedKnots);
}

void FConservativeFallbackBuilder::MoveAlignedKnotChains(
	const TMap<UEdGraphNode*, FVector2D>& Alignments, const TConstArrayView<UEdGraphNode*> OrderedKnots
)
{
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> AlignedKnotNeighbours;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		const UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
		const UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
		if (!Alignments.Contains(Source) || !Alignments.Contains(Target)) { continue; }
		AlignedKnotNeighbours.FindOrAdd(Source).AddUnique(Target);
		AlignedKnotNeighbours.FindOrAdd(Target).AddUnique(Source);
	}
	TSet<const UEdGraphNode*> VisitedAlignedKnots;
	for (UEdGraphNode* Start : OrderedKnots)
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
		(void)TryGroupPositions(ChainGroup, Alignments, EReadabilityImprovement::Optional);
	}
}

void FConservativeFallbackBuilder::MoveAlignedKnotsOneByOne(
	const TMap<UEdGraphNode*, FVector2D>& Alignments, const TConstArrayView<UEdGraphNode*> OrderedKnots
)
{
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		EFallbackMove Any = EFallbackMove::Kept;
		for (UEdGraphNode* Knot : OrderedKnots)
		{
			Any = AnyMoved(Any, TryPosition(*Knot, Alignments.FindChecked(Knot)));
		}
		if (Any == EFallbackMove::Kept) { break; }
	}
}

FString FConservativeFallbackBuilder::DescribeKeptRerouteColumns(
	const TMap<UEdGraphNode*, FVector2D>& Alignments, const TConstArrayView<UEdGraphNode*> OrderedKnots
) const
{
	int32 RejectedAlignmentCount = 0;
	TArray<FString> Rejections;
	for (UEdGraphNode* Knot : OrderedKnots)
	{
		const FVector2D* Position = Result.Positions.Find(Knot);
		if (Position == nullptr || Position->Equals(Alignments.FindChecked(Knot), ReadabilityEpsilon)) { continue; }
		++RejectedAlignmentCount;
		if (Rejections.Num() >= MaxListedRerouteRejections) { continue; }
		const FString Rejection = LastRejectedMoves.FindRef(Knot);
		Rejections.Add(
			Rejection.IsEmpty() ? FString::Printf(TEXT("'%s' was not readability-safe"), *Knot->GetName()) : Rejection
		);
	}
	if (RejectedAlignmentCount == 0) { return FString(); }
	return FString::Printf(
		TEXT("Kept %d authored reroute column(s): %s%s."),
		RejectedAlignmentCount,
		*FString::Join(Rejections, TEXT("; ")),
		RejectedAlignmentCount > Rejections.Num() ? TEXT("; additional rejections omitted") : TEXT("")
	);
}

bool FConservativeFallbackBuilder::HasMovedSince(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions) const
{
	if (PreviousPositions.Num() != Result.Positions.Num()) { return true; }
	for (const TPair<UEdGraphNode*, FVector2D>& Position : Result.Positions)
	{
		const FVector2D* PreviousPosition = PreviousPositions.Find(Position.Key);
		if (PreviousPosition == nullptr || !PreviousPosition->Equals(Position.Value, ReadabilityEpsilon))
		{
			return true;
		}
	}
	return false;
}

void FConservativeFallbackBuilder::ReportUnalignedNodes()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		if (Result.Diagnostics.Num() >= MaxFallbackDiagnostics || Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>())
		{
			continue;
		}
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		const FString* Rejection = LastRejectedMoves.Find(Node.Node);
		if (Position == nullptr || Rejection == nullptr) { continue; }
		const double GridX = FMath::GridSnap(Position->X, Context.Rules.LayoutCellSize);
		if (FMath::IsNearlyEqual(Position->X, GridX, ReadabilityEpsilon)) { continue; }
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

void FConservativeFallbackBuilder::CountMovedNodes()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		Result.MovedNodeCount += Position != nullptr && !Position->Equals(Node.OriginalPosition, ReadabilityEpsilon) ? 1
																													 : 0;
	}
}

void FConservativeFallbackBuilder::ReportUnenforcedGaps()
{
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		if (Result.Diagnostics.Num() >= MaxFallbackDiagnostics || !IsPreferredExecutionEdge(Edge)) { continue; }
		ReportUnenforcedGap(Edge);
	}
}

void FConservativeFallbackBuilder::ReportUnenforcedGap(const FAdapterEdgeRecord& Edge)
{
	const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
	const FVector2D* SourcePosition = Result.Positions.Find(Source);
	const FVector2D* TargetPosition = Result.Positions.Find(Target);
	const FString* Rejection = LastForwardExecutionShiftRejections.Find(Target);
	if (Rejection == nullptr) { Rejection = LastRejectedMoves.Find(Target); }
	if (SourceRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr || Rejection == nullptr)
	{
		return;
	}
	const double Gap = TargetPosition->X - (SourcePosition->X + (*SourceRecord)->Size.X);
	if (Gap + ReadabilityEpsilon >= Context.Rules.LayoutCellSize) { return; }
	Result.Diagnostics.Add(
		FString::Printf(TEXT("Could not enforce the full gap for %s because %s."), *DescribeEdge(Edge), **Rejection)
	);
}

[[nodiscard]]
FConservativeFallbackResult BuildConservativeFallback(
	const FReadabilityEvaluationContext& ReadabilityContext,
	TConstArrayView<FAdapterEdgeRecord> LayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions,
	const TSet<const UEdGraphNode*>& LockedNodes,
	FFindGlobalRegression FindGlobalRegression
)
{
	return FConservativeFallbackBuilder(ReadabilityContext, LayoutEdges, PreferredPositions, LockedNodes, FindGlobalRegression)
		.Build();
}

enum class ERefinementStep : uint8
{
	Continue,
	Stop,
};

using FRebuildPreferredPositions =
	TFunctionRef<TOptional<TMap<UEdGraphNode*, FVector2D>>(const TMap<UEdGraphNode*, FVector2D>&)>;
using FFindAdditionalRegression = TFunctionRef<FString(const TMap<UEdGraphNode*, FVector2D>&)>;

class FConvergedFallbackBuilder
{
public:
	FConvergedFallbackBuilder(
		const FReadabilityEvaluationContext& InOriginalContext,
		TConstArrayView<FAdapterEdgeRecord> InLayoutEdges,
		const TMap<UEdGraphNode*, FVector2D>& InPreferredPositions,
		FRebuildPreferredPositions InRebuildPreferredPositions,
		FFindAdditionalRegression InFindAdditionalRegression
	);
	FConvergedFallbackBuilder(const FConvergedFallbackBuilder&) = delete;
	FConvergedFallbackBuilder& operator=(const FConvergedFallbackBuilder&) = delete;

	[[nodiscard]]
	FConservativeFallbackResult Build();

private:
	[[nodiscard]]
	ERefinementStep RunRefinementPass(int32 Pass);
	[[nodiscard]]
	TOptional<TMap<UEdGraphNode*, FVector2D>> PreferredPositionsForPass(int32 Pass) const;
	[[nodiscard]]
	int32 CountPreferredMoves(const TMap<UEdGraphNode*, FVector2D>& RefinedPreferredPositions) const;
	[[nodiscard]]
	FConservativeFallbackResult RunRefinement(const TMap<UEdGraphNode*, FVector2D>& RefinedPreferredPositions) const;
	[[nodiscard]]
	TArray<FAdapterNodeRecord> RecordsAtAcceptedPositions(TConstArrayView<FAdapterNodeRecord> Nodes) const;
	[[nodiscard]]
	FString FindAuthoredBaselineRegression(
		const TMap<UEdGraphNode*, FVector2D>& Positions, EHorizontalSpacingGrowth SpacingGrowth
	) const;
	void RecordRefinement(int32 Pass, int32 PreferredMoveCount, const FConservativeFallbackResult& Refined);
	[[nodiscard]]
	ERefinementStep AcceptOrLockRefinement(FConservativeFallbackResult& Refined);
	[[nodiscard]]
	ERefinementStep LockUnsafeMoves(const FConservativeFallbackResult& Refined, const FString& CombinedRegression);
	void ReportUnprovenFixedPoint();
	void ReportStepCounts();
	void CountMovedNodes();
	[[nodiscard]]
	EHorizontalSpacingGrowth AcceptedSpacingGrowth() const;

	const FReadabilityEvaluationContext& OriginalContext;
	const TConstArrayView<FAdapterEdgeRecord> LayoutEdges;
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions;
	const FRebuildPreferredPositions RebuildPreferredPositions;
	const FFindAdditionalRegression FindAdditionalRegression;
	const int32 MaximumRefinementPasses;

	FConservativeFallbackResult Combined;
	TSet<const UEdGraphNode*> LockedNodes;
	bool bReachedFixedPoint = false;
	int32 RefinementPassCount = 0;
};

FConvergedFallbackBuilder::FConvergedFallbackBuilder(
	const FReadabilityEvaluationContext& InOriginalContext,
	const TConstArrayView<FAdapterEdgeRecord> InLayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& InPreferredPositions,
	const FRebuildPreferredPositions InRebuildPreferredPositions,
	const FFindAdditionalRegression InFindAdditionalRegression
)
	: OriginalContext(InOriginalContext)
	, LayoutEdges(InLayoutEdges)
	, PreferredPositions(InPreferredPositions)
	, RebuildPreferredPositions(InRebuildPreferredPositions)
	, FindAdditionalRegression(InFindAdditionalRegression)
	, MaximumRefinementPasses(FMath::Clamp(InOriginalContext.AuthoredNodes.Num() * 4, 8, 128))
{
}

FConservativeFallbackResult FConvergedFallbackBuilder::Build()
{
	Combined.Positions = OriginalContext.OriginalPositions;
	Combined.Readability = OriginalContext.OriginalReadability;
	for (int32 Pass = 0; Pass < MaximumRefinementPasses; ++Pass)
	{
		if (RunRefinementPass(Pass) == ERefinementStep::Stop) { break; }
	}
	ReportUnprovenFixedPoint();
	ReportStepCounts();
	Combined.bReachedFixedPoint = bReachedFixedPoint;
	CountMovedNodes();
	return MoveTemp(Combined);
}

ERefinementStep FConvergedFallbackBuilder::RunRefinementPass(const int32 Pass)
{
	++RefinementPassCount;
	const TOptional<TMap<UEdGraphNode*, FVector2D>> RefinedPreferredPositions = PreferredPositionsForPass(Pass);
	if (!RefinedPreferredPositions.IsSet())
	{
		Combined.Diagnostics.Add(TEXT("Could not rebuild the preferred layout while converging the conservative fallback."));
		return ERefinementStep::Stop;
	}
	const int32 PreferredMoveCount = CountPreferredMoves(*RefinedPreferredPositions);
	FConservativeFallbackResult Refined = RunRefinement(*RefinedPreferredPositions);
	RecordRefinement(Pass, PreferredMoveCount, Refined);
	if (Refined.Readability.bWorkBudgetExhausted)
	{
		Combined.Diagnostics.Add(
			TEXT("Could not prove the conservative layout is a fixed point because its refinement budget was exhausted.")
		);
		return ERefinementStep::Stop;
	}
	if (Refined.bTrialBudgetExhausted)
	{
		Combined.Diagnostics.Add(
			TEXT("Could not prove the conservative layout is a fixed point because a trial move exhausted its work budget.")
		);
		return ERefinementStep::Stop;
	}
	if (Refined.MovedNodeCount == 0)
	{
		bReachedFixedPoint = true;
		return ERefinementStep::Stop;
	}
	return AcceptOrLockRefinement(Refined);
}

TOptional<TMap<UEdGraphNode*, FVector2D>> FConvergedFallbackBuilder::PreferredPositionsForPass(const int32 Pass) const
{
	if (Pass == 0) { return PreferredPositions; }
	return RebuildPreferredPositions(Combined.Positions);
}

int32 FConvergedFallbackBuilder::CountPreferredMoves(const TMap<UEdGraphNode*, FVector2D>& RefinedPreferredPositions) const
{
	int32 PreferredMoveCount = 0;
	for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
	{
		const FVector2D* AcceptedPosition = Combined.Positions.Find(Node.Node);
		const FVector2D* PreferredPosition = RefinedPreferredPositions.Find(Node.Node);
		const bool bMoves = AcceptedPosition != nullptr && PreferredPosition != nullptr
						 && !AcceptedPosition->Equals(*PreferredPosition, ReadabilityEpsilon);
		PreferredMoveCount += bMoves ? 1 : 0;
	}
	return PreferredMoveCount;
}

FConservativeFallbackResult FConvergedFallbackBuilder::RunRefinement(
	const TMap<UEdGraphNode*, FVector2D>& RefinedPreferredPositions
) const
{
	const TArray<FAdapterNodeRecord> RefinementReadabilityNodes =
		RecordsAtAcceptedPositions(OriginalContext.ReadabilityNodes);
	const TArray<FAdapterNodeRecord> RefinementAuthoredNodes = RecordsAtAcceptedPositions(OriginalContext.AuthoredNodes);
	const FReadabilityEvaluationContext RefinementContext{
		RefinementReadabilityNodes, RefinementAuthoredNodes, OriginalContext.Edges, OriginalContext.PinRecords,
		Combined.Positions,         Combined.Readability,    OriginalContext.Rules,
	};
	return BuildConservativeFallback(
		RefinementContext,
		LayoutEdges,
		RefinedPreferredPositions,
		LockedNodes,
		[this](const TMap<UEdGraphNode*, FVector2D>& Positions, const EHorizontalSpacingGrowth SpacingGrowth)
		{ return FindAuthoredBaselineRegression(Positions, SpacingGrowth); }
	);
}

TArray<FAdapterNodeRecord> FConvergedFallbackBuilder::RecordsAtAcceptedPositions(const TConstArrayView<FAdapterNodeRecord> Nodes) const
{
	TArray<FAdapterNodeRecord> Records;
	Records.Reserve(Nodes.Num());
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		FAdapterNodeRecord& Copy = Records.Add_GetRef(Node);
		if (const FVector2D* Position = Combined.Positions.Find(Copy.Node)) { Copy.OriginalPosition = *Position; }
	}
	return Records;
}

FString FConvergedFallbackBuilder::FindAuthoredBaselineRegression(
	const TMap<UEdGraphNode*, FVector2D>& Positions, const EHorizontalSpacingGrowth SpacingGrowth
) const
{
	const bool bCumulativeBroadGrowth = Combined.bUsedBroadHorizontalSpacingExpansion
									 || SpacingGrowth == EHorizontalSpacingGrowth::Broad;
	const FCandidateReadabilityEvaluation Evaluation = EvaluateReadabilityCandidate(
		OriginalContext,
		Positions,
		EWirePaths::Current,
		bCumulativeBroadGrowth ? EHorizontalSpacingGrowth::Broad : EHorizontalSpacingGrowth::Limited
	);
	if (!Evaluation.Regression.IsEmpty()) { return Evaluation.Regression; }
	return FindAdditionalRegression(Positions);
}

void FConvergedFallbackBuilder::RecordRefinement(
	const int32 Pass, const int32 PreferredMoveCount, const FConservativeFallbackResult& Refined
)
{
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
}

ERefinementStep FConvergedFallbackBuilder::AcceptOrLockRefinement(FConservativeFallbackResult& Refined)
{
	FCandidateReadabilityEvaluation CombinedEvaluation =
		EvaluateReadabilityCandidate(OriginalContext, Refined.Positions, EWirePaths::Current, AcceptedSpacingGrowth());
	const bool bBudgetExhausted = CombinedEvaluation.Metrics.bWorkBudgetExhausted;
	FString CombinedRegression = CombinedEvaluation.Regression;
	if (CombinedRegression.IsEmpty() && !bBudgetExhausted)
	{
		CombinedRegression = FindAdditionalRegression(Refined.Positions);
	}
	if (bBudgetExhausted)
	{
		Combined.Diagnostics.Add(TEXT(
			"Could not prove the conservative layout is a fixed point because the combined safety check "
			"exhausted its deterministic work budget."
		));
		return ERefinementStep::Stop;
	}
	if (!CombinedRegression.IsEmpty()) { return LockUnsafeMoves(Refined, CombinedRegression); }
	Combined.Positions = MoveTemp(Refined.Positions);
	Combined.Readability = MoveTemp(CombinedEvaluation.Metrics);
	return ERefinementStep::Continue;
}

ERefinementStep FConvergedFallbackBuilder::LockUnsafeMoves(const FConservativeFallbackResult& Refined, const FString& CombinedRegression)
{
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
	const TArray<const UEdGraphNode*>& RejectedMoves = ChangedReroutes.IsEmpty() ? ChangedSemanticNodes : ChangedReroutes;
	const int32 PreviousLockedNodeCount = LockedNodes.Num();
	LockedNodes.Append(RejectedMoves);
	const int32 NewlyLockedNodeCount = LockedNodes.Num() - PreviousLockedNodeCount;
	if (NewlyLockedNodeCount <= 0)
	{
		Combined.Diagnostics.Add(
			FString::Printf(
				TEXT("Could not constrain an unsafe refinement because it contained no new movable nodes: %s."), *CombinedRegression
			)
		);
		return ERefinementStep::Stop;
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
	return ERefinementStep::Continue;
}

void FConvergedFallbackBuilder::ReportUnprovenFixedPoint()
{
	if (bReachedFixedPoint || RefinementPassCount < MaximumRefinementPasses) { return; }
	Combined.Diagnostics.Add(
		TEXT("Could not prove the conservative layout is a fixed point within its deterministic refinement-pass limit.")
	);
}

void FConvergedFallbackBuilder::ReportStepCounts()
{
	if (Combined.EvaluatedStepCount <= 0) { return; }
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

void FConvergedFallbackBuilder::CountMovedNodes()
{
	Combined.MovedNodeCount = 0;
	for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
	{
		const FVector2D* Position = Combined.Positions.Find(Node.Node);
		Combined.MovedNodeCount +=
			Position != nullptr && !Position->Equals(Node.OriginalPosition, ReadabilityEpsilon) ? 1 : 0;
	}
}

EHorizontalSpacingGrowth FConvergedFallbackBuilder::AcceptedSpacingGrowth() const
{
	return Combined.bUsedBroadHorizontalSpacingExpansion ? EHorizontalSpacingGrowth::Broad
														 : EHorizontalSpacingGrowth::Limited;
}

[[nodiscard]]
FConservativeFallbackResult BuildConvergedConservativeFallback(
	const FReadabilityEvaluationContext& OriginalContext,
	TConstArrayView<FAdapterEdgeRecord> LayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions,
	FRebuildPreferredPositions RebuildPreferredPositions,
	FFindAdditionalRegression FindAdditionalRegression
)
{
	return FConvergedFallbackBuilder(
			   OriginalContext, LayoutEdges, PreferredPositions, RebuildPreferredPositions, FindAdditionalRegression
	)
		.Build();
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

const TCHAR* const CommentNonMembersMetadataKey = TEXT("GraphFormatter.CommentNonMembers");
const TCHAR* const CommentSplitOfMetadataKey = TEXT("GraphFormatter.CommentSplitOf");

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
	if (&Comment == &Candidate || Candidate.GetGraph() != &Graph) { return false; }

	return StrictlyContains(ResolveCurrentNodeBounds(Comment, Geometry), ResolveCurrentNodeBounds(Candidate, Geometry));
}

[[nodiscard]]
bool ArePinsReciprocallyLinked(const UEdGraphPin* First, const UEdGraphPin* Second)
{
	return First != nullptr && Second != nullptr && First->LinkedTo.Contains(Second) && Second->LinkedTo.Contains(First);
}

[[nodiscard]]
bool IsWellLinkedKnot(const UK2Node_Knot* Knot, const UEdGraphPin* PreviousOutput, const TOptional<int32> ExpectedPreviousLinks)
{
	const UEdGraphPin* KnotInput = Knot != nullptr ? Knot->GetInputPin() : nullptr;
	const UEdGraphPin* KnotOutput = Knot != nullptr ? Knot->GetOutputPin() : nullptr;
	return Knot != nullptr && KnotInput != nullptr && KnotOutput != nullptr && PreviousOutput != nullptr
		&& (!ExpectedPreviousLinks.IsSet() || PreviousOutput->LinkedTo.Num() == *ExpectedPreviousLinks)
		&& KnotInput->LinkedTo.Num() == 1 && ArePinsReciprocallyLinked(PreviousOutput, KnotInput);
}

[[nodiscard]]
bool IsExecMergeInput(const UEdGraphPin& Pin)
{ return CVarRerouteExecMergeInputs.GetValueOnAnyThread() != 0 && IsExecutionPin(Pin) && Pin.LinkedTo.Num() > 1; }

[[nodiscard]]
bool IsWellLinkedRouteEnd(const UEdGraphPin& LastOutput, const UEdGraphPin& InputPin, const int32 ExpectedLinks)
{
	return LastOutput.LinkedTo.Num() == ExpectedLinks && (InputPin.LinkedTo.Num() == 1 || IsExecMergeInput(InputPin))
		&& ArePinsReciprocallyLinked(&LastOutput, &InputPin);
}

[[nodiscard]]
bool IsGeneratedRouteTopologyValid(const FAdapterEdgeRecord& Edge, TConstArrayView<UEdGraphNode*> OrderedKnots)
{
	if (Edge.OutputPin == nullptr || Edge.InputPin == nullptr || OrderedKnots.IsEmpty()) { return false; }
	const UEdGraphPin* PreviousOutput = Edge.OutputPin;
	TOptional<int32> ExpectedLinks;
	for (UEdGraphNode* Node : OrderedKnots)
	{
		const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
		if (!IsWellLinkedKnot(Knot, PreviousOutput, ExpectedLinks)) { return false; }
		PreviousOutput = Knot->GetOutputPin();
		ExpectedLinks = 1 + FK2RerouteRouter::GetGeneratedTapKeys(Knot).Num();
	}
	return IsWellLinkedRouteEnd(*PreviousOutput, *Edge.InputPin, *ExpectedLinks);
}

[[nodiscard]]
FBox2D InflateBox(const FBox2D& Bounds, const double Amount)
{ return Bounds.ExpandBy(FMath::Max(0.0, Amount)); }

[[nodiscard]]
FBox2D SnapBoxToGrid(FBox2D Box, const double GridSize)
{
	Box.Min.X = FMath::FloorToDouble(Box.Min.X / GridSize) * GridSize;
	Box.Min.Y = FMath::FloorToDouble(Box.Min.Y / GridSize) * GridSize;
	Box.Max.X = FMath::CeilToDouble(Box.Max.X / GridSize) * GridSize;
	Box.Max.Y = FMath::CeilToDouble(Box.Max.Y / GridSize) * GridSize;
	return Box;
}

struct FFallbackComment
{
	const UEdGraphNode_Comment* Comment = nullptr;
	FBox2D OriginalBounds = FBox2D(EForceInit::ForceInit);
	TSet<const UEdGraphNode*> Members;
};

struct FFallbackCommentInputs
{
	const UEdGraph& Graph;
	const FGraphGeometrySnapshot& Geometry;
	const TSet<UEdGraphNode*>& IgnoredKnots;
	TMap<const UEdGraphNode*, FVector2D> NodeSizes;
	double CommentPadding = 0.0;
	double GridSize = 1.0;
};

enum class EViolationScan : uint8
{
	Continue,
	Stop,
};

using FVisitViolation = TFunctionRef<EViolationScan(const FString&)>;

class FFallbackCommentGuard
{
public:
	FFallbackCommentGuard(
		FFallbackCommentInputs InInputs, TArray<FFallbackComment> InComments, const TMap<UEdGraphNode*, FVector2D>& AuthoredPositions
	);
	FFallbackCommentGuard(const FFallbackCommentGuard&) = delete;
	FFallbackCommentGuard& operator=(const FFallbackCommentGuard&) = delete;

	[[nodiscard]]
	FString FindNewViolation(const TMap<UEdGraphNode*, FVector2D>& Positions) const;

private:
	struct FCommentPlan
	{
		const TMap<UEdGraphNode*, FVector2D>& Positions;
		TMap<const UEdGraphNode*, FBox2D> Bounds;
	};

	[[nodiscard]]
	FString FindViolation(const TMap<UEdGraphNode*, FVector2D>& Positions, FVisitViolation Visit) const;
	[[nodiscard]]
	FCommentPlan PlanCommentBounds(const TMap<UEdGraphNode*, FVector2D>& Positions) const;
	[[nodiscard]]
	FString FindCandidateViolation(
		const FFallbackComment& Record, const FCommentPlan& Plan, const UEdGraphNode& Candidate, FVisitViolation Visit
	) const;
	[[nodiscard]]
	FBox2D NodeBounds(const UEdGraphNode& Node, const TMap<UEdGraphNode*, FVector2D>& Positions) const;
	[[nodiscard]]
	bool IsIgnoredCandidate(const FFallbackComment& Record, const UEdGraphNode* Candidate) const;

	const FFallbackCommentInputs Inputs;
	const TArray<FFallbackComment> Comments;
	TSet<FString> AuthoredViolations;
};

FFallbackCommentGuard::FFallbackCommentGuard(
	FFallbackCommentInputs InInputs, TArray<FFallbackComment> InComments, const TMap<UEdGraphNode*, FVector2D>& AuthoredPositions
)
	: Inputs(MoveTemp(InInputs))
	, Comments(MoveTemp(InComments))
{
	(void)FindViolation(
		AuthoredPositions,
		[this](const FString& Violation)
		{
			AuthoredViolations.Add(Violation);
			return EViolationScan::Continue;
		}
	);
}

FString FFallbackCommentGuard::FindNewViolation(const TMap<UEdGraphNode*, FVector2D>& Positions) const
{
	return FindViolation(
		Positions,
		[this](const FString& Violation)
		{ return AuthoredViolations.Contains(Violation) ? EViolationScan::Continue : EViolationScan::Stop; }
	);
}

FString FFallbackCommentGuard::FindViolation(const TMap<UEdGraphNode*, FVector2D>& Positions, const FVisitViolation Visit) const
{
	const FCommentPlan Plan = PlanCommentBounds(Positions);
	for (const FFallbackComment& Record : Comments)
	{
		for (const TObjectPtr<UEdGraphNode>& Pointer : Inputs.Graph.Nodes)
		{
			const UEdGraphNode* Candidate = Pointer.Get();
			if (IsIgnoredCandidate(Record, Candidate)) { continue; }
			FString Violation = FindCandidateViolation(Record, Plan, *Candidate, Visit);
			if (!Violation.IsEmpty()) { return Violation; }
		}
	}
	return FString();
}

FFallbackCommentGuard::FCommentPlan FFallbackCommentGuard::PlanCommentBounds(const TMap<UEdGraphNode*, FVector2D>& Positions) const
{
	FCommentPlan Plan{ Positions, {} };
	for (const FFallbackComment& Record : Comments)
	{
		FBox2D Content(EForceInit::ForceInit);
		for (const UEdGraphNode* Member : Record.Members)
		{
			const FBox2D* Nested = Plan.Bounds.Find(Member);
			Content += Nested != nullptr ? *Nested : NodeBounds(*Member, Positions);
		}
		const FBox2D Planned = Content.bIsValid ? InflateBox(Content, Inputs.CommentPadding) : Record.OriginalBounds;
		Plan.Bounds.Add(Record.Comment, SnapBoxToGrid(Planned, Inputs.GridSize));
	}
	return Plan;
}

FString FFallbackCommentGuard::FindCandidateViolation(
	const FFallbackComment& Record, const FCommentPlan& Plan, const UEdGraphNode& Candidate, const FVisitViolation Visit
) const
{
	const FBox2D& Planned = Plan.Bounds.FindChecked(Record.Comment);
	const FBox2D* CandidateComment = Plan.Bounds.Find(&Candidate);
	const FBox2D CandidateBounds = CandidateComment != nullptr ? *CandidateComment : NodeBounds(Candidate, Plan.Positions);
	const FBox2D OriginalCandidateBounds = ResolveCurrentNodeBounds(Candidate, Inputs.Geometry);
	const bool bCapturesNewNode = StrictlyContains(Planned, CandidateBounds)
							   && !StrictlyContains(Record.OriginalBounds, OriginalCandidateBounds);
	if (bCapturesNewNode)
	{
		const FString Violation = FString::Printf(
			TEXT("comment '%s' would capture unrelated node '%s'"), *Record.Comment->GetName(), *Candidate.GetName()
		);
		if (Visit(Violation) == EViolationScan::Stop) { return Violation; }
	}
	if (CandidateComment == nullptr) { return FString(); }
	const bool bNested = StrictlyContains(Planned, CandidateBounds) || StrictlyContains(CandidateBounds, Planned);
	const bool bNewOverlap = Planned.Intersect(CandidateBounds) && !bNested
						  && !Record.OriginalBounds.Intersect(OriginalCandidateBounds);
	if (!bNewOverlap) { return FString(); }
	const FString Violation =
		FString::Printf(TEXT("comment '%s' would overlap comment '%s'"), *Record.Comment->GetName(), *Candidate.GetName());
	return Visit(Violation) == EViolationScan::Stop ? Violation : FString();
}

FBox2D FFallbackCommentGuard::NodeBounds(const UEdGraphNode& Node, const TMap<UEdGraphNode*, FVector2D>& Positions) const
{
	const FVector2D* Position = Positions.Find(const_cast<UEdGraphNode*>(&Node));
	const FVector2D* Size = Inputs.NodeSizes.Find(&Node);
	return Position != nullptr && Size != nullptr ? MakeNodeBox(*Position, *Size)
												  : ResolveCurrentNodeBounds(Node, Inputs.Geometry);
}

bool FFallbackCommentGuard::IsIgnoredCandidate(const FFallbackComment& Record, const UEdGraphNode* Candidate) const
{
	return Candidate == nullptr || Candidate == Record.Comment || Record.Members.Contains(Candidate)
		|| Inputs.IgnoredKnots.Contains(Candidate);
}

[[nodiscard]]
double SnapUp(const double Value, const double GridSize)
{
	if (GridSize <= UE_DOUBLE_SMALL_NUMBER) { return Value; }
	return FMath::CeilToDouble(Value / GridSize) * GridSize;
}

[[nodiscard]]
K2Layout::EBranchSlicePacking ToBranchSlicePacking(const EGraphBranchPathPacking Packing)
{
	switch (Packing)
	{
		case EGraphBranchPathPacking::WholePath:
			return K2Layout::EBranchSlicePacking::WholeSlice;
		case EGraphBranchPathPacking::ColumnsAndWires:
			return K2Layout::EBranchSlicePacking::ColumnsAndWires;
		case EGraphBranchPathPacking::Columns:
			return K2Layout::EBranchSlicePacking::Columns;
	}
	return K2Layout::EBranchSlicePacking::Columns;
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

EExecutionRootKind ClassifyExecutionRoot(const UEdGraphNode& Node)
{
	bool bHasExecutionOutput = false;
	bool bHasLinkedExecutionInput = false;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
		bHasExecutionOutput |= Pin->Direction == EGPD_Output;
		bHasLinkedExecutionInput |= Pin->Direction == EGPD_Input && !Pin->LinkedTo.IsEmpty();
	}
	return bHasExecutionOutput && !bHasLinkedExecutionInput ? EExecutionRootKind::Root : EExecutionRootKind::NotRoot;
}

TArray<const UEdGraphNode_Comment*> CommentsInStableOrder(const UEdGraph& Graph)
{
	TArray<const UEdGraphNode_Comment*> Comments;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get())) { Comments.Add(Comment); }
	}
	Comments.Sort([&Graph](const UEdGraphNode_Comment& Left, const UEdGraphNode_Comment& Right)
				  { return MakeStableNodeKey(Graph, Left) < MakeStableNodeKey(Graph, Right); });
	return Comments;
}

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

namespace
{
constexpr double WorseThanAuthoredTolerance = 0.01;

FK2FormatResult AddWorseThanAuthoredReport(FK2FormatResult Result)
{
	if (Result.Status == EK2FormatStatus::Formatted && Result.ScoresWorseThanAuthored())
	{
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("Report: the formatted layout scores worse than the authored graph (readability penalty %.2f, was %.2f)."),
				Result.FormattedReadabilityPenalty.GetValue(),
				Result.AuthoredReadabilityPenalty.GetValue()
			)
		);
	}
	return Result;
}
} // namespace

FK2FormatResult FK2GraphFormatter::Format(
	SGraphEditor& GraphEditor,
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const EK2WireRouting WireRouting
)
{
	const FGraphFormattingStyle Style = FGraphFormattingStyle::LoadForGraph(Graph);
	return AddWorseThanAuthoredReport(FormatWithRerouteCleanup(&GraphEditor, Graph, Geometry, Scope, WireRouting, Style));
}

FK2FormatResult FK2GraphFormatter::Format(
	UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry, const TSet<UEdGraphNode*>& Scope, const EK2WireRouting WireRouting
)
{
	const FGraphFormattingStyle Style = FGraphFormattingStyle::LoadForGraph(Graph);
	return AddWorseThanAuthoredReport(FormatWithRerouteCleanup(nullptr, Graph, Geometry, Scope, WireRouting, Style));
}

bool FK2FormatResult::ScoresWorseThanAuthored() const
{
	if (!AuthoredReadabilityPenalty.IsSet() || !FormattedReadabilityPenalty.IsSet()) { return false; }
	double Reference = AuthoredReadabilityPenalty.GetValue();
	if (StartWiresUnderNodes.IsSet() && WiresUnderNodesBeforeCleanup.IsSet())
	{
		const int32 AddedByCleanup = StartWiresUnderNodes.GetValue() - WiresUnderNodesBeforeCleanup.GetValue();
		Reference = FMath::Min(Reference, Reference - AddedByCleanup * ReadabilityWeights::WireThroughNode);
	}
	return FormattedReadabilityPenalty.GetValue() > Reference + WorseThanAuthoredTolerance;
}

namespace
{
using FScopeFormatter = TFunctionRef<FK2FormatResult(const TSet<UEdGraphNode*>&, EK2TransactionOwner)>;

constexpr const TCHAR* NestedTransactionReason =
	TEXT("removing them needs this format's own undo step, and it runs inside another transaction.");

[[nodiscard]]
bool StyleAllowsRerouteCleanup(const FGraphFormattingStyle& Style)
{
	return Style.bIsValid && !Style.bDisableFormat && Style.bReplaceAuthoredReroutes
		&& Style.LayoutMode == EGraphFormatterK2LayoutMode::FullReflow;
}

[[nodiscard]]
FK2FormatResult KeepAuthorKnots(FK2FormatResult Result, const int32 KnotCount, const FString& Reason)
{
	Result.Diagnostics.Add(FString::Printf(TEXT("Kept %d author reroute node(s): %s"), KnotCount, *Reason));
	return Result;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> GraphNodePositions(const UEdGraph& Graph)
{
	TMap<UEdGraphNode*, FVector2D> Positions;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (Node != nullptr) { Positions.Add(Node.Get(), FVector2D(Node->NodePosX, Node->NodePosY)); }
	}
	return Positions;
}

[[nodiscard]]
bool IsAcceptedCleanFormat(const FK2FormatResult& Result)
{
	return Result.Status == EK2FormatStatus::Formatted || Result.WasModified()
		|| (Result.Status == EK2FormatStatus::NoChanges && !Result.bSafetyRejected);
}

[[nodiscard]]
FK2FormatResult WithCleanupWireScore(FK2FormatResult Result, const FPhysicalWireNodeMetrics& AuthoredWireNodes)
{
	if (!AuthoredWireNodes.bMeasurementIncomplete && !AuthoredWireNodes.bWorkBudgetExhausted)
	{
		Result.WiresUnderNodesBeforeCleanup = AuthoredWireNodes.WiresThroughNodes.Num();
	}
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Score: drawn wires under nodes before the reroute cleanup %d%s."),
			AuthoredWireNodes.WiresThroughNodes.Num(),
			Result.WiresUnderNodesBeforeCleanup.IsSet() ? TEXT("") : TEXT(" (incomplete)")
		)
	);
	return Result;
}

class FKnotSelection
{
public:
	FKnotSelection(SGraphEditor* InGraphEditor, const TConstArrayView<UK2Node_Knot*> Knots)
		: GraphEditor(InGraphEditor)
	{
		if (GraphEditor == nullptr) { return; }
		for (UK2Node_Knot* Knot : Knots)
		{
			if (GraphEditor->GetSelectedNodes().Contains(Knot)) { SelectedKnots.Add(Knot); }
		}
	}

	void Deselect() const
	{
		if (GraphEditor == nullptr) { return; }
		for (UEdGraphNode* Knot : SelectedKnots)
		{
			GraphEditor->SetNodeSelection(Knot, false);
		}
	}

	void Reselect() const
	{
		if (GraphEditor == nullptr) { return; }
		for (UEdGraphNode* Knot : SelectedKnots)
		{
			GraphEditor->SetNodeSelection(Knot, true);
		}
	}

private:
	SGraphEditor* GraphEditor;
	TArray<UEdGraphNode*> SelectedKnots;
};

class FRerouteCleanupFormat
{
public:
	FRerouteCleanupFormat(
		SGraphEditor* InGraphEditor,
		UEdGraph& InGraph,
		const TSet<UEdGraphNode*>& InScope,
		FK2RerouteCleanup& InCleanup,
		const FScopeFormatter InFormatScope
	)
		: Graph(InGraph)
		, Scope(InScope)
		, Cleanup(InCleanup)
		, FormatScope(InFormatScope)
		, KnotCount(InCleanup.GetKnots().Num())
		, Selection(InGraphEditor, InCleanup.GetKnots())
		, PackageState(InGraph)
	{
	}

	[[nodiscard]]
	FK2FormatResult Run(const FPhysicalWireNodeMetrics& AuthoredWireNodes);

private:
	[[nodiscard]]
	FK2FormatResult FormatWithoutKnots() const;
	[[nodiscard]]
	FK2FormatResult RollBack(FK2FormatResult Result);
	[[nodiscard]]
	FK2FormatResult RetryWithKnots(const FString& RejectedMessage);
	[[nodiscard]]
	FK2FormatResult Accept(FK2FormatResult Result, const FPhysicalWireNodeMetrics& AuthoredWireNodes) const;
	[[nodiscard]]
	FK2FormatResult MarkKnotOnlyChange(FK2FormatResult Result) const;

	UEdGraph& Graph;
	const TSet<UEdGraphNode*>& Scope;
	FK2RerouteCleanup& Cleanup;
	FScopeFormatter FormatScope;
	int32 KnotCount;
	FKnotSelection Selection;
	FPackageDirtyState PackageState;
	TOptional<FScopedTransaction> Transaction;
	FGuid TransactionId;
};

FK2FormatResult FRerouteCleanupFormat::Run(const FPhysicalWireNodeMetrics& AuthoredWireNodes)
{
	Transaction.Emplace(LOCTEXT("FormatAndRouteK2GraphTransaction", "Format and Route Blueprint Graph"));
	if (!Transaction->IsOutstanding())
	{
		return KeepAuthorKnots(FormatScope(Scope, EK2TransactionOwner::Format), KnotCount, UndoUnavailableMessage);
	}
	TransactionId = GetTopTransactionId();
	if (TValueOrError<void, FString> Applied = Cleanup.Apply(Graph); Applied.HasError())
	{
		Transaction->Cancel();
		PackageState.RestoreAfterFailure();
		return KeepAuthorKnots(FormatScope(Scope, EK2TransactionOwner::Format), KnotCount, Applied.GetError() + TEXT("."));
	}
	Selection.Deselect();
	FK2FormatResult Result = FormatWithoutKnots();
	if (Result.bCallerMustRollBack) { return RollBack(MoveTemp(Result)); }
	if (!IsAcceptedCleanFormat(Result)) { return RetryWithKnots(Result.Message); }
	return Accept(MoveTemp(Result), AuthoredWireNodes);
}

FK2FormatResult FRerouteCleanupFormat::FormatWithoutKnots() const
{
	TSet<UEdGraphNode*> CleanScope = Scope;
	for (UK2Node_Knot* Knot : Cleanup.GetKnots())
	{
		CleanScope.Remove(Knot);
	}
	return FormatScope(CleanScope, EK2TransactionOwner::Caller);
}

FK2FormatResult FRerouteCleanupFormat::RollBack(FK2FormatResult Result)
{
	const EOwnUndo Undo = UndoOwnTransaction(Transaction, TransactionId);
	Graph.NotifyGraphChanged();
	Result.bCallerMustRollBack = false;
	if (Undo == EOwnUndo::Failed)
	{
		Graph.MarkPackageDirty();
		Result.RemovedKnotCount = KnotCount;
		Result.Message += TEXT(" Automatic rollback failed. Use Undo now.");
		return Result;
	}
	PackageState.RestoreAfterFailure();
	Selection.Reselect();
	Result.Message += TEXT(" The whole format, including the removed reroute nodes, was rolled back.");
	return Result;
}

FK2FormatResult FRerouteCleanupFormat::RetryWithKnots(const FString& RejectedMessage)
{
	Cleanup.Restore(Graph);
	Transaction->Cancel();
	PackageState.RestoreAfterFailure();
	Graph.NotifyGraphChanged();
	Selection.Reselect();
	FK2FormatResult Retry = FormatScope(Scope, EK2TransactionOwner::Format);
	Retry.Diagnostics.Insert(
		FString::Printf(
			TEXT("Kept %d author reroute node(s): the format without them ended with '%s'."), KnotCount, *RejectedMessage
		),
		0
	);
	return Retry;
}

FK2FormatResult FRerouteCleanupFormat::Accept(FK2FormatResult Result, const FPhysicalWireNodeMetrics& AuthoredWireNodes) const
{
	Cleanup.Commit();
	Result.RemovedKnotCount = KnotCount;
	FK2FormatResult Scored = WithCleanupWireScore(MoveTemp(Result), AuthoredWireNodes);
	if (Scored.Status == EK2FormatStatus::NoChanges) { return MarkKnotOnlyChange(MoveTemp(Scored)); }
	Scored.Message += FString::Printf(TEXT(" Removed %d author reroute node(s)."), KnotCount);
	return Scored;
}

FK2FormatResult FRerouteCleanupFormat::MarkKnotOnlyChange(FK2FormatResult Result) const
{
	Result.Status = EK2FormatStatus::Formatted;
	Result.Message = FString::Printf(TEXT("Removed %d author reroute node(s); no node had to move."), KnotCount);
	if (UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(&Graph))
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}
	else
	{
		Graph.MarkPackageDirty();
	}
	Graph.NotifyGraphChanged();
	return Result;
}
} // namespace

FK2FormatResult FK2GraphFormatter::FormatWithRerouteCleanup(
	SGraphEditor* GraphEditor,
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const EK2WireRouting WireRouting,
	const FGraphFormattingStyle& Style
)
{
	const FAbsorbedCommentMembers NoAbsorbedMembers;
	const auto FormatScope = [&](const TSet<UEdGraphNode*>& FormatNodes, const EK2TransactionOwner Owner)
	{
		return FormatInternal(
			{ GraphEditor, &Graph, &Geometry, &FormatNodes, WireRouting, &NoAbsorbedMembers, 0, nullptr, &Style, Owner }
		);
	};
	const bool bCleanupPossible = WireRouting == EK2WireRouting::Route && Geometry.IsReady() && CanFormat(Graph, Scope)
							   && StyleAllowsRerouteCleanup(Style);
	if (!bCleanupPossible) { return FormatScope(Scope, EK2TransactionOwner::Format); }
	FK2RerouteCleanup Cleanup;
	Cleanup.Find(Graph, Scope);
	if (Cleanup.IsEmpty()) { return FormatScope(Scope, EK2TransactionOwner::Format); }
	if (GEditor == nullptr || GEditor->IsTransactionActive())
	{
		return KeepAuthorKnots(
			FormatScope(Scope, EK2TransactionOwner::Format), Cleanup.GetKnots().Num(), NestedTransactionReason
		);
	}
	FRerouteCleanupFormat CleanupFormat(GraphEditor, Graph, Scope, Cleanup, FormatScope);
	// WHY: this runs before any format run, where checks always used the spline shape; kept so the cleanup score is unchanged.
	const FPhysicalWireNodeMetrics AuthoredWireNodes = MeasurePhysicalWireNodeIntersections(
		Graph, Geometry, GraphNodePositions(Graph), EWireCheckShape::Spline, Style.WorkBudgetPerPass
	);
	return CleanupFormat.Run(AuthoredWireNodes);
}

struct FCommentSplit
{
	UEdGraphNode_Comment* Source = nullptr;
	TArray<UEdGraphNode*> Members;
	FBox2D Bounds = FBox2D(EForceInit::ForceInit);
	TArray<const UEdGraphNode*> NonMembers;
	FName Name;
};

struct FLogicalLayoutEdge
{
	const UEdGraphPin* InputPin = nullptr;
	FString Key;
	bool bThroughExecKnot = false;
};

using FRoutePairs = TArray<TPair<FString, FValidatedGeneratedRoute>>;

struct FRawTidyComponents
{
	TMap<UEdGraphNode*, int32> ByNode;
	TMap<int32, int32> Sizes;
};

struct FTidyOffsetSamples
{
	TMap<int32, TArray<double>> X;
	TMap<int32, TArray<double>> Y;
};

struct FPinRecordPair
{
	const FAdapterPinRecord* Output = nullptr;
	const FAdapterPinRecord* Input = nullptr;

	[[nodiscard]]
	bool HaveSameKind() const
	{ return Output->bExecution == Input->bExecution; }
	[[nodiscard]]
	bool AreBothExecution() const
	{ return Output->bExecution && Input->bExecution; }
	[[nodiscard]]
	bool AreBothPreferredExecutionPorts() const
	{ return Output->bPreferredExecutionPort && Input->bPreferredExecutionPort; }
};

struct FComponentPlacement
{
	int32 ComponentIndex = INDEX_NONE;
	FBox2D BaseBounds = FBox2D(EForceInit::ForceInit);
	FVector2D Shift = FVector2D::ZeroVector;
	FString FirstBlocker;
	int32 AlignedBlocker = INDEX_NONE;

	[[nodiscard]]
	bool IsUnshifted() const
	{ return Shift.X == 0.0 && Shift.Y == 0.0; }
};

enum class EComponentPlacementCheck : uint8
{
	Clear,
	Blocked,
	AlignedToBlocker,
};

struct FComponentPlacementCheck
{
	EComponentPlacementCheck Outcome = EComponentPlacementCheck::Clear;
	double RequiredVerticalShift = 0.0;
	FString FirstBlocker;
	int32 AlignedBlocker = INDEX_NONE;
	double AlignedHorizontalShift = 0.0;

	[[nodiscard]]
	bool NeedsFirstBlocker(const FComponentPlacement& Placement) const
	{ return Placement.FirstBlocker.IsEmpty() && FirstBlocker.IsEmpty(); }

	void Block(const double RequiredShift)
	{
		Outcome = EComponentPlacementCheck::Blocked;
		RequiredVerticalShift = FMath::Max(RequiredVerticalShift, RequiredShift);
	}

	void AlignTo(const int32 Blocker, const double HorizontalShift)
	{
		Outcome = EComponentPlacementCheck::AlignedToBlocker;
		AlignedBlocker = Blocker;
		AlignedHorizontalShift = HorizontalShift;
	}
};

namespace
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

struct FRouteEndpoints
{
	UEdGraphNode* OutputNode = nullptr;
	UEdGraphPin* OutputPin = nullptr;
	int32 OutputPinIndex = INDEX_NONE;
	UEdGraphNode* InputNode = nullptr;
	UEdGraphPin* InputPin = nullptr;
	int32 InputPinIndex = INDEX_NONE;
};

struct FAcceptedGeneratedRoute
{
	FString Key;
	FValidatedGeneratedRoute Route;
};

enum class ERouteKeyVersion : uint8
{
	Current,
	Legacy,
};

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

enum class ELogicalPath : uint8
{
	Direct,
	ThroughGeneratedRoute,
};

struct FPendingLogicalLink
{
	UEdGraphPin* Pin = nullptr;
	ELogicalPath Path = ELogicalPath::Direct;
};

struct FEdgeRecordEnd
{
	const FAdapterNodeRecord* Node = nullptr;
	UEdGraphPin* Pin = nullptr;
	const FAdapterPinRecord* PinRecord = nullptr;
};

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

using FKnotEdgeMap = TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>;

struct FTidyKnotNet
{
	TArray<UEdGraphNode*> Knots;
	TSet<int32> EndComponents;
	bool bOutsidePlan = false;
};

struct FKnotNetWalk
{
	TArray<UEdGraphNode*> Pending;
	TSet<UEdGraphNode*>& VisitedKnots;
	FTidyKnotNet Net;
};

void QueueUnvisitedKnot(UEdGraphNode* Knot, FKnotNetWalk& Walk)
{
	if (Walk.VisitedKnots.Contains(Knot)) { return; }
	Walk.VisitedKnots.Add(Knot);
	Walk.Pending.Add(Knot);
}

struct FKnotNetBlock
{
	TMap<UEdGraphNode*, FVector2D> Positions;
	TMap<UEdGraphNode*, FBox2D> Obstacles;
};

struct FNodePinSummary
{
	bool bHasExecutionPin = false;
	bool bHasLinkedExecutionPin = false;
	bool bHasLinkedDataOutput = false;
};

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

struct FPinOrder
{
	int32 PinIndex = 0;
	int32 Direction = 0;
	int32 Kind = 0;
};

class FPinOrdinals
{
public:
	[[nodiscard]]
	FPinOrder Assign(const UEdGraphPin& Pin, const int32 PinIndex)
	{
		const bool bInput = Pin.Direction == EGPD_Input;
		const int32 Direction = bInput ? Input++ : Output++;
		if (!IsExecutionPin(Pin)) { return FPinOrder{ PinIndex, Direction, Direction }; }
		return FPinOrder{ PinIndex, Direction, bInput ? ExecutionInput++ : ExecutionOutput++ };
	}

private:
	int32 Input = 0;
	int32 Output = 0;
	int32 ExecutionInput = 0;
	int32 ExecutionOutput = 0;
};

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

constexpr int32 MaxExecKnotChainHops = 64;

struct FPinSpan
{
	double Right = TNumericLimits<double>::Lowest();
	double Top = TNumericLimits<double>::Max();
	double Bottom = TNumericLimits<double>::Lowest();
};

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

struct FEndpointShift
{
	FVector2D Output = FVector2D::ZeroVector;
	FVector2D Input = FVector2D::ZeroVector;
};

struct FPlannedKnot
{
	FVector2D TopLeft = FVector2D::ZeroVector;
	FVector2D Center = FVector2D::ZeroVector;
};

struct FGeneratedRoutePlan
{
	TMap<UEdGraphNode*, FVector2D> KnotPositions;
	TMap<FString, TArray<FVector2D>> Waypoints;
};

enum class EKnotPlan : uint8
{
	Planned,
	Conflict,
};

[[nodiscard]]
bool IsPlannableGeneratedTrunk(const FAdapterEdgeRecord& Edge)
{
	const bool bHasGeneratedKnots = Edge.bExistingGeneratedRoute && !Edge.ExistingGeneratedKnots.IsEmpty();
	const bool bOneWaypointPerKnot = Edge.ExistingGeneratedKnots.Num() == Edge.ExistingRouteWaypoints.Num();
	return bHasGeneratedKnots && bOneWaypointPerKnot && Edge.TapOfKey.IsEmpty();
}

enum class ERouteInstall : uint8
{
	Skipped,
	Installed,
};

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
} // namespace

enum class ECommentReach : uint8
{
	Ancestors,
	Descendants,
};

class FK2GraphFormatter::FFormatRun
{
public:
	explicit FFormatRun(const FFormatRequest& Request);
	FFormatRun(const FFormatRun&) = delete;
	FFormatRun& operator=(const FFormatRun&) = delete;

	[[nodiscard]]
	FK2FormatResult Execute();

private:
	enum class EStep : uint8
	{
		Continue,
		Finished,
	};
	using FStep = EStep (FFormatRun::*)();

	[[nodiscard]]
	bool RoutesWires() const
	{ return WireRouting == EK2WireRouting::Route; }

	[[nodiscard]]
	FFormatRequest MakeRequest() const
	{
		return { GraphEditor,      &Graph,         &Geometry,           &Scope,          WireRouting,
				 &AbsorbedMembers, MembershipPass, TidyPinnedPositions, &RequestedStyle, TransactionOwner };
	}

	EStep PrepareStyle();
	EStep CheckFormatPreconditions();
	EStep RememberSelection();
	EStep CollectGeneratedRouteKeys();
	EStep ValidateGeneratedRoutes();
	EStep AddSharedLaneTaps();
	void CollectKnotTaps(const FString& TrunkKey, const FValidatedGeneratedRoute& Trunk, int32 KnotIndex, FRoutePairs& TapRoutes);
	[[nodiscard]]
	TOptional<FString> DataTapKey(const UEdGraphPin& SourcePin, const UEdGraphPin* Reader) const;
	EStep BuildNodeRecords();
	EStep BuildLayoutNodes();
	void AddLayoutNode(int32 NodeIndex);
	[[nodiscard]]
	bool IsLayoutPure(const FAdapterNodeRecord& AdapterNode) const;
	void AssignEntryIdentity(const FAdapterNodeRecord& AdapterNode, K2Layout::FNodeSnapshot& LayoutNode) const;
	void AddLayoutPorts(const FAdapterNodeRecord& AdapterNode, K2Layout::FNodeSnapshot& LayoutNode);
	[[nodiscard]]
	FAdapterPinRecord MakePinRecord(const FAdapterNodeRecord& AdapterNode, const UEdGraphPin& Pin, const FPinOrder& Order) const;
	EStep BuildCommentGroups();
	EStep BuildEdgeRecords();
	void AddEdgeRecordsFrom(const FAdapterNodeRecord& AdapterNode, UEdGraphPin& OutputPin, const FAdapterPinRecord& OutputPinRecord);
	void AddEdgeRecord(const FEdgeRecordEnd& Output, const FEdgeRecordEnd& Input, ELogicalPath Path);
	EStep AttachGeneratedRoutes();
	EStep CollectAuthoredLaneChains();
	[[nodiscard]]
	bool StartsAuthoredDataLane(const FAdapterEdgeRecord& Edge) const;
	[[nodiscard]]
	TOptional<FAuthoredLaneChain> TraceAuthoredLaneChain(const FAdapterEdgeRecord& Edge) const;
	[[nodiscard]]
	UEdGraphPin* LaneChainKnotExit(UEdGraphNode* Current, const FAuthoredLaneChain& Chain) const;
	[[nodiscard]]
	bool HasRecordedDataReader(const FAuthoredLaneChain& Chain) const;
	[[nodiscard]]
	FString AuthoredLaneChainKey(const FAuthoredLaneChain& Chain) const;
	void RegisterAuthoredLaneChain(FAuthoredLaneChain Chain);
	void RemoveLaneKnotsFromLayoutSnapshot();
	[[nodiscard]]
	bool IsLaneKnotKey(const FString& Key) const;
	EStep CollectAuthoredExecKnots();
	[[nodiscard]]
	bool IsAuthoredExecKnotStart(const UK2Node_Knot* First) const;
	[[nodiscard]]
	UEdGraphPin* ExecKnotChainReader(const UK2Node_Knot& First) const;
	[[nodiscard]]
	UEdGraphPin* SoleRecordedKnotExit(const UK2Node_Knot* Knot, const TArray<const UEdGraphNode*>& Path) const;
	[[nodiscard]]
	bool IsRecordedReaderPin(const UEdGraphPin& Pin) const;
	[[nodiscard]]
	bool IsExecKnotReaderKey(const FString& Key) const;
	EStep AddLayoutEdges();
	[[nodiscard]]
	bool IsHiddenLaneSource(const FAdapterEdgeRecord& Edge) const;
	[[nodiscard]]
	FLogicalLayoutEdge LogicalLayoutEdgeOf(const FAdapterEdgeRecord& Edge) const;
	[[nodiscard]]
	const FAdapterNodeRecord& NodeRecordOfPin(const UEdGraphPin& Pin) const;
	[[nodiscard]]
	FString ExecKnotEdgeKey(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin) const;
	void AddLogicalLayoutEdge(const FAdapterEdgeRecord& Edge, const FLogicalLayoutEdge& Logical);
	EStep CollectBoundaryEdges();
	void AddBoundaryEdge(UEdGraphPin& ScopePin, UEdGraphPin* LinkedPin);
	[[nodiscard]]
	UEdGraphNode* OutsideNodeOf(const UEdGraphPin* LinkedPin) const;
	[[nodiscard]]
	TOptional<FPinRecordPair> EnsurePinRecordPair(UEdGraphPin& OutputPin, UEdGraphPin& InputPin);
	[[nodiscard]]
	FString PhysicalEdgeKey(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin, const FPinRecordPair& Records) const;
	EStep CollectOutsideEdges();
	[[nodiscard]]
	bool IsReadabilityWireNode(const UEdGraphNode* Node) const;
	[[nodiscard]]
	bool IsReadabilityInput(const UEdGraphPin* InputPin) const;
	void AddOutsideEdge(UEdGraphPin& OutputPin, UEdGraphPin* InputPin);
	EStep CollectGeneratedRouteEdges();
	void AddGeneratedRouteEdge(const FString& Key, const FValidatedGeneratedRoute& Route);
	void KeepOutsideEndStationary(UEdGraphNode& OutputNode, UEdGraphNode& InputNode);
	EStep BuildReadabilityNodeRecords();
	EStep BuildLayoutSettings();
	void ResolveGridSizes();
	void ApplySpacingSettings();
	void ApplyStyleRuleSettings();
	void ApplySwitchSettings();
	void ApplyDataLaneSettings();
	void ReportLayoutSettings();
	EStep PlanLayout();
	enum class EFixedPoint : uint8
	{
		Reached,
		NotReached,
	};
	enum class ERefinePass : uint8
	{
		Changed,
		Stable,
		Stopped,
	};
	[[nodiscard]]
	bool NeedsFixedPoint() const;
	EFixedPoint RefineToFixedPoint();
	ERefinePass RefineOnce();
	void ReportUnstableLayout();
	[[nodiscard]]
	bool IsLayoutPlanRejected() const;
	EStep CollectCoreRouteWaypoints();
	EStep ChooseLayoutAnchor();
	struct FLayoutAnchors
	{
		FVector2D Authored;
		FVector2D Planned;
	};
	[[nodiscard]]
	FVector2D AuthoredTopLeft() const;
	[[nodiscard]]
	const FAdapterNodeRecord* RecordForPlannedNode(const K2Layout::FPlannedNodePosition& PlannedNode) const;
	[[nodiscard]]
	FLayoutAnchors CanonicalAnchors() const;
	[[nodiscard]]
	bool ScopeCoversWholeGraph() const;
	EStep JoinTidyLoneNodes();
	[[nodiscard]]
	FRawTidyComponents CollectRawTidyComponents() const;
	[[nodiscard]]
	TSet<int32> CommentHostsOf(const UEdGraphNode& Lone, int32 LoneComponent, const FRawTidyComponents& Raw) const;
	EStep ComputeTidyOffsets();
	[[nodiscard]]
	FTidyOffsetSamples CollectTidyOffsetSamples();
	void ExtendAuthoredTopLeft(int32 Component, const FVector2D& Position);
	[[nodiscard]]
	bool IsUnjoinedTidyRoot(
		const K2Layout::FPlannedNodePosition& LayoutNode, int32 PlannedIndex, const FAdapterNodeRecord& Record
	) const;
	void StoreTidyComponentOffsets(FTidyOffsetSamples& Samples);
	EStep PlaceLayoutNodes();
	EStep CollectFixedObstacles();
	[[nodiscard]]
	TSet<UEdGraphNode*> MovableGeneratedKnots() const;
	[[nodiscard]]
	bool MovesWithFormat(const UEdGraphNode& Node, const TSet<UEdGraphNode*>& MovableKnots) const;
	[[nodiscard]]
	bool EnclosesScopeNode(const UEdGraphNode_Comment& Comment) const;
	EStep OrderComponents();
	EStep PlaceTidyKnotNets();
	[[nodiscard]]
	FKnotEdgeMap CollectKnotEdges() const;
	[[nodiscard]]
	TMap<int32, TArray<UEdGraphNode*>> GroupKnotNetsByComponent(const FKnotEdgeMap& KnotEdges) const;
	[[nodiscard]]
	FTidyKnotNet WalkKnotNet(UEdGraphNode* Start, const FKnotEdgeMap& KnotEdges, TSet<UEdGraphNode*>& VisitedKnots) const;
	[[nodiscard]]
	bool IsKnotOutsideTidyPlan(UEdGraphNode* Knot) const;
	void FollowKnotNetEdge(const UEdGraphNode* Knot, const FAdapterEdgeRecord& Edge, FKnotNetWalk& Walk) const;
	[[nodiscard]]
	TOptional<int32> TidyNetComponent(const FTidyKnotNet& Net) const;
	void ReserveKnotNetSpace(int32 Component, const TArray<UEdGraphNode*>& Knots);
	[[nodiscard]]
	FKnotNetBlock BuildKnotNetBlock(int32 Component, const TArray<UEdGraphNode*>& Knots) const;
	[[nodiscard]]
	FVector2D KnotStartPosition(UEdGraphNode* Knot) const;
	void GrowComponentBounds(int32 Component, const TMap<UEdGraphNode*, FVector2D>& Knots);
	EStep FindTidyStarts();
	EStep FindPinnedComponents();
	EStep ResolveComponentCollisions();
	[[nodiscard]]
	TOptional<FComponentPlacement> PlaceComponentClear(int32 ComponentIndex) const;
	[[nodiscard]]
	FComponentPlacementCheck CheckFixedObstacles(const FComponentPlacement& Placement) const;
	[[nodiscard]]
	FComponentPlacementCheck CheckPlacedComponents(const FComponentPlacement& Placement, FComponentPlacementCheck Check) const;
	[[nodiscard]]
	TOptional<double> BlockerAlignedShift(const FComponentPlacement& Placement, int32 Blocker) const;
	[[nodiscard]]
	bool ArePinnedComponentsApart(int32 Component, int32 Other) const;
	void CommitComponentPlacement(const FComponentPlacement& Placement);
	EStep ApplyComponentShifts();
	EStep AlignPreservedReroutes();
	EStep PlaceLaneChainKnots();
	[[nodiscard]]
	TMap<UEdGraphNode*, FBox2D> BuildLaneChainObstacles() const;
	[[nodiscard]]
	TArray<TPair<FBox2D, TArray<FVector2D>>> BuildDirectWireChecks() const;
	[[nodiscard]]
	TOptional<TArray<FVector2D>> PlannedDirectWireEndpoints(const FAdapterEdgeRecord& Edge) const;
	void ApplyLaneChainKnots(const TMap<UEdGraphNode*, FVector2D>& LaneKnots);
	EStep PlaceExecKnots();
	void PlaceExecKnot(const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin);
	[[nodiscard]]
	TOptional<FVector2D> ExecKnotLaneStart(const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin) const;
	[[nodiscard]]
	TOptional<FVector2D> ExecMergePosition(const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin, const FVector2D& Start) const;
	[[nodiscard]]
	TOptional<FPinSpan> SingleSourcePinSpan(const UEdGraphPin& KnotInput) const;
	[[nodiscard]]
	TOptional<FVector2D> MergeSourceAnchor(const UEdGraphPin* Source, const UEdGraphNode* ExpectedNode) const;
	[[nodiscard]]
	FVector2D MergeKnotPosition(const FPinSpan& Sources, double LaneTop) const;
	[[nodiscard]]
	bool MergeKnotHitsNode(const FVector2D& Merge) const;
	[[nodiscard]]
	bool MergeBoxHitsPlannedNode(const FBox2D& MergeBox) const;
	[[nodiscard]]
	bool MergeBoxHitsStationaryNode(const FBox2D& MergeBox) const;
	EStep PlaceEndNodesOnPinRows();
	EStep PlaceKnotNets();
	[[nodiscard]]
	TSet<const UEdGraphNode*> KnotsExcludedFromNets() const;
	void AlignAuthoredRerouteColumns(const TSet<const UEdGraphNode*>& Excluded);
	[[nodiscard]]
	TMap<UEdGraphNode*, FBox2D> KnotNetObstacles() const;
	EStep SeparateCommentFrames();
	EStep PlanGeneratedKnots();
	[[nodiscard]]
	TOptional<FEndpointShift> GeneratedRouteEndpointShift(const FAdapterEdgeRecord& Edge) const;
	[[nodiscard]]
	TOptional<FVector2D> PinAnchorShift(const UEdGraphPin& Pin) const;
	[[nodiscard]]
	EKnotPlan PlanGeneratedTrunk(FAdapterEdgeRecord& Edge, const FEndpointShift& Shift, FGeneratedRoutePlan& Plan);
	[[nodiscard]]
	FPlannedKnot PlanGeneratedKnot(const FAdapterEdgeRecord& Edge, const FEndpointShift& Shift, int32 KnotIndex) const;
	[[nodiscard]]
	EKnotPlan ClaimGeneratedKnot(UEdGraphNode* Knot, const FVector2D& TopLeft, FGeneratedRoutePlan& Plan);
	EStep FailConflictingGeneratedKnot();
	void PlanGeneratedTaps(TMap<FString, TArray<FVector2D>>& Waypoints);
	void CopyPlannedWaypointsToReadabilityEdges(const TMap<FString, TArray<FVector2D>>& Waypoints);
	EStep CollectCandidatePositions();
	EStep ApplyTidyPins();
	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> PinnedBlockShifts() const;
	void DropRoutesTouchingPinnedNodes();
	EStep DecideTidySections();
	EStep MeasureCandidate();
	[[nodiscard]]
	FReadabilityRules ReadabilityRules() const;
	[[nodiscard]]
	FPhysicalWireNodeMetrics MeasurePhysicalWires(
		const TMap<UEdGraphNode*, FVector2D>& Positions, const TMap<FString, TArray<FVector2D>>* PlannedRouteOverrides = nullptr
	) const;
	EStep ReportCandidateAnalysis();
	EStep ReportPrimaryRegression();
	EStep TryConservativeFallback();
	EStep RejectUnsafeLayout();
	EStep CollectNodeChanges();
	EStep CollectAffectedComments();
	[[nodiscard]]
	bool IsReachedFromAffected(
		const UEdGraphNode_Comment& Comment, const TSet<UEdGraphNode*>& AffectedNodes, ECommentReach Reach
	) const;
	EStep BuildCommentRecords();
	EStep PlanCommentBounds();
	EStep SplitComments();
	EStep CollectCommentChanges();
	EStep GrowCommentsAroundEnclosed();
	EStep RepeatForAbsorbedMembers();
	EStep ReportCommentGrowth();
	EStep RecollectCommentChanges();
	EStep ReportEnclosedNonMembers();
	void ReportMembersLeavingUnselectedComments();
	void ReportMembersLeaving(const UEdGraphNode_Comment& Comment);
	[[nodiscard]]
	bool WasAbsorbedInto(const UEdGraphNode& Comment, const UEdGraphNode& Node) const;
	void ReportUnabsorbedNonMembers(
		const UEdGraphNode& Comment, const FString& CommentName, const TArray<const UEdGraphNode*>& NonMembers
	);
	void ReportPartialCommentOverlaps(const FCommentRecord& Record);
	[[nodiscard]]
	bool IsUnreportedPartialOverlap(const FCommentRecord& Record, const UEdGraphNode_Comment& Other) const;
	EStep PrepareRouting();
	EStep PlanRoutedLayout();
	EStep StopWhenUnchanged();
	EStep ScoreResult();
	EStep BeginTransaction();
	EStep ApplyNodeAndCommentMoves();
	EStep ApplyCommentSplits();
	void ResetToRecordedMembers(UEdGraphNode_Comment& Comment);
	void CreateCommentPiece(const FCommentSplit& Split);
	UEdGraphNode_Comment& NewCommentNode(FName Name);
	void RecordSplitOrigin(const UEdGraphNode_Comment& Piece, const UEdGraphNode_Comment& Source);
	EStep ApplyReroutes();
	void DetachSkippedRoutes(const TSet<const UEdGraphNode*>& KnotsBeforeApply);
	EStep RollBackFailedReroutes();
	EStep ScoreAppliedLayout();
	EStep FinishWhenUnmodified();
	EStep ClearCommentMetadata();
	EStep MarkGraphModified();
	EStep ReportOutcome();

	bool IsCommentMember(const UEdGraphNode_Comment& Comment, const UEdGraphNode& Candidate) const;
	const FAdapterPinRecord* EnsurePinRecord(UEdGraphPin& RequiredPin);
	int32 TidyComponentOf(const K2Layout::FPlannedNodePosition& LayoutNode, int32 PlannedIndex) const;
	FSliceBoxes BuildSliceBoxes() const;
	TArray<FKnotNetBand> BuildCommentBands() const;
	[[nodiscard]]
	TArray<FKnotNetBand> GatherCommentBandMembers() const;
	[[nodiscard]]
	bool IsCommentBandMember(const UEdGraphNode_Comment& Comment, const UEdGraphNode* Node, const FVector2D* Size) const;
	void AddCommentBandMembers(const UEdGraphNode_Comment& Comment, FKnotNetBand& Band) const;
	void BuildRerouteInputs();
	[[nodiscard]]
	bool AvoidsOtherBranchPaths() const;
	[[nodiscard]]
	bool HasPlannedAnchor(const UEdGraphPin& Pin) const;
	[[nodiscard]]
	FVector2D PlannedAnchorOf(const UEdGraphPin& Pin) const;
	[[nodiscard]]
	TOptional<int32> PlannedComponentOf(UEdGraphNode* Node) const;
	[[nodiscard]]
	bool IsReservationOnly(const FAdapterEdgeRecord& Edge) const;
	void AddPlannedRerouteEdge(const FAdapterEdgeRecord& Edge, const FSliceBoxes& RouteSlices);
	void SetPreferredRoute(FRerouteEdge& RerouteEdge, const FAdapterEdgeRecord& Edge);
	void KeepGeneratedRoute(FRerouteEdge& RerouteEdge, const FAdapterEdgeRecord& Edge);
	void FollowExecutionCoreRoute(FRerouteEdge& RerouteEdge) const;
	void FollowDataCoreLane(FRerouteEdge& RerouteEdge) const;
	void SetColumnLanes(FRerouteEdge& RerouteEdge) const;
	[[nodiscard]]
	TArray<FVector2D> ColumnsBetweenAnchors(const FRerouteEdge& RerouteEdge, int32 OutputComponent, int32 InputComponent) const;
	[[nodiscard]]
	static TArray<FVector2D> MergeCloseSpans(TConstArrayView<FVector2D> Spans);
	void AddGutterLanes(FRerouteEdge& RerouteEdge, int32 OutputComponent, int32 InputComponent) const;
	void SetBranchPathLanes(FRerouteEdge& RerouteEdge, const FSliceBoxes& RouteSlices) const;
	[[nodiscard]]
	int32 RankSpanOf(const FRerouteEdge& RerouteEdge) const;
	void AddGeneratedRouteReservations(const TSet<FString>& AddedRerouteKeys);
	void AddGeneratedRouteReservation(const FString& StableKey, const FValidatedGeneratedRoute& ExistingRoute);
	[[nodiscard]]
	FVector2D FinalOrAuthoredPosition(const UEdGraphNode& Node) const;
	[[nodiscard]]
	FVector2D RoutePinOffset(const UEdGraphPin& Pin) const;
	[[nodiscard]]
	static int32 EarlierPinsInDirection(const UEdGraphPin& Pin);
	void AddRerouteObstacles();
	FRerouteSettings MakeRerouteSettings() const;

	struct FStaircaseGroup
	{
		UEdGraphNode* Reader = nullptr;
		const UEdGraphPin* ReaderPin = nullptr;
		UEdGraphNode* Knot = nullptr;
		double Row = TNumericLimits<double>::Max();
	};
	enum class EStaircaseFit : uint8
	{
		Fits,
		DoesNotFit,
	};
	[[nodiscard]]
	TArray<UEdGraphNode*> StaircaseSources() const;
	void PlaceStaircase(UEdGraphNode& Source);
	[[nodiscard]]
	TOptional<TArray<FStaircaseGroup>> CollectStaircaseGroups(const UEdGraphNode& Source) const;
	[[nodiscard]]
	EStaircaseFit AddStaircaseOutput(
		const UEdGraphPin& Pin, const UEdGraphNode& Source, double SourceY, TArray<FStaircaseGroup>& Groups
	) const;
	[[nodiscard]]
	TOptional<FStaircaseGroup> FollowToTerminal(const UEdGraphPin& Pin, const UEdGraphNode& Source) const;
	[[nodiscard]]
	bool IsOwnExecKnot(UK2Node_Knot& Knot, const UEdGraphNode& Source) const;
	[[nodiscard]]
	static bool IsLinkedOnlyTo(const UEdGraphPin& Pin, const UEdGraphNode& Source, const UEdGraphNode* Knot);
	[[nodiscard]]
	static bool IsStaircaseTerminal(const UEdGraphNode& Node, const UEdGraphNode& Source, const UEdGraphNode* Knot);
	[[nodiscard]]
	double StaircaseSourceRight(const UEdGraphNode& Source) const;
	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> StaircasePositions(const UEdGraphNode& Source, TConstArrayView<FStaircaseGroup> Groups) const;
	[[nodiscard]]
	double FirstFreeStaircaseX(double X, double Y, const FVector2D& Size, TConstArrayView<FBox2D> ReaderBoxes) const;
	[[nodiscard]]
	bool OverlapsUnplacedNode(const FBox2D& Box, const TMap<UEdGraphNode*, FVector2D>& Placed) const;
	[[nodiscard]]
	bool OverlapsStationaryNode(const FBox2D& Box) const;
	[[nodiscard]]
	bool IsStaircaseBlocked(const TMap<UEdGraphNode*, FVector2D>& Placed) const;
	[[nodiscard]]
	bool HasTerminalOnWireRow(
		const UEdGraphNode& Source, TConstArrayView<FStaircaseGroup> Groups, const TMap<UEdGraphNode*, FVector2D>& Placed
	) const;
	void ApplyStaircase(UEdGraphNode& Source, const TMap<UEdGraphNode*, FVector2D>& Placed);
	void MoveStaircaseNode(UEdGraphNode& Node, const FVector2D& Position);
	void ForgetStaircaseRoutes(UEdGraphNode& Source, const TMap<UEdGraphNode*, FVector2D>& Placed);

	struct FFrameMembership
	{
		TArray<FString> Keys;
		TMap<FString, TArray<int32>> Members;
	};
	struct FCommentFrameSet
	{
		TArray<UEdGraphNode*> Nodes;
		FFrameMembership Membership;
		TSet<FString> UnsplittableKeys;
		TArray<EEnclosureCounting> Counted;
		TArray<int32> Bands;
	};
	struct FCommentFrameGroups
	{
		TArray<TArray<int32>> Groups;
		TArray<FString> Keys;
	};
	enum class EFrameShift : uint8
	{
		None,
		Moved,
	};
	[[nodiscard]]
	FCommentFrameSet CollectCommentFrames() const;
	[[nodiscard]]
	TArray<UEdGraphNode*> PlannedFrameNodes() const;
	[[nodiscard]]
	FFrameMembership CollectFrameMembership(
		TConstArrayView<const UEdGraphNode_Comment*> Comments, TConstArrayView<UEdGraphNode*> Nodes
	) const;
	[[nodiscard]]
	TSet<FString> UnsplittableFrameKeys(TConstArrayView<const UEdGraphNode_Comment*> Comments) const;
	[[nodiscard]]
	TArray<EEnclosureCounting> FrameEnclosureCounting(TConstArrayView<UEdGraphNode*> Nodes) const;
	[[nodiscard]]
	FCommentFrameSpacing CommentFrameSpacing() const;
	[[nodiscard]]
	TArray<int32> FrameBands(TConstArrayView<UEdGraphNode*> Nodes) const;
	[[nodiscard]]
	TArray<FBox2D> PlannedFrameBoxes(TConstArrayView<UEdGraphNode*> Nodes) const;
	[[nodiscard]]
	FCommentFrameGroups SliceCommentFrames(const FCommentFrameSet& Frames, TConstArrayView<FBox2D> Boxes) const;
	[[nodiscard]]
	TArray<TArray<int32>> SlicesOfFrame(const FCommentFrameSet& Frames, const FString& Key, TConstArrayView<FBox2D> Boxes) const;
	[[nodiscard]]
	EFrameShift SeparateCommentFramesOnce(const FCommentFrameSet& Frames);
	[[nodiscard]]
	EFrameShift ShiftFramesSideways(
		const FCommentFrameSet& Frames, TConstArrayView<FBox2D> Boxes, const FCommentFrameGroups& Groups
	);
	void ShiftFramesDown(double Line, double Delta);
	void ShiftLanesDown(double Line, double Delta);
	void ShiftComponentBoundsDown(double Line, double Delta);
	void ShiftFramesRight(TConstArrayView<UEdGraphNode*> FrameNodes, const FCommentFrameSideShift& Side);
	void ShiftLanesRight(const FCommentFrameSideShift& Side);
	void ShiftComponentBoundsRight(const FCommentFrameSideShift& Side);
	void ForEachExecutionRouteWaypoint(TFunctionRef<void(FVector2D& Waypoint, double OffsetY)> Visit);

	struct FSplitCandidates
	{
		TArray<UEdGraphNode*> Nodes;
		TArray<FBox2D> Boxes;
		TArray<EEnclosureCounting> Counted;
		TMap<const UEdGraphNode*, int32> Indices;
	};
	struct FCommentClusters
	{
		TArray<TArray<UEdGraphNode*>> Members;
		TArray<FBox2D> Bounds;
		int32 SplitEnclosed = 0;
		int32 WholeEnclosed = 0;
	};
	using FSplitCoverage = TMap<const UEdGraphNode_Comment*, FBox2D>;
	[[nodiscard]]
	FBox2D PlannedNodeBox(const UEdGraphNode& Node) const;
	[[nodiscard]]
	FSplitCandidates CollectSplitCandidates() const;
	[[nodiscard]]
	TOptional<FCommentClusters> SplitRecord(const FCommentRecord& Record, const FSplitCandidates& Candidates) const;
	[[nodiscard]]
	bool IsSplittableRecord(const FCommentRecord& Record, const FSplitCandidates& Candidates) const;
	[[nodiscard]]
	static TArray<int32> MemberIndicesOf(const FCommentRecord& Record, const FSplitCandidates& Candidates);
	[[nodiscard]]
	FCommentClusters ClustersOfSlices(TConstArrayView<TArray<int32>> Slices, TConstArrayView<UEdGraphNode*> Nodes) const;
	[[nodiscard]]
	FBox2D ContentOf(TConstArrayView<UEdGraphNode*> Members) const;
	[[nodiscard]]
	int32 CountEnclosedNonMembers(const FBox2D& Bounds, const TArray<UEdGraphNode*>& Members) const;
	void ApplyCommentSplit(FCommentRecord& Record, FCommentClusters Clusters, FSplitCoverage& SplitCoverage);
	[[nodiscard]]
	FCommentClusters DropRerouteOnlyClusters(const FCommentRecord& Record, FCommentClusters Clusters, FSplitCoverage& SplitCoverage);
	[[nodiscard]]
	static FCommentClusters WithoutRerouteOnlyClusters(const FCommentClusters& Clusters);
	void AddCommentSplits(UEdGraphNode_Comment* Source, const FCommentClusters& Clusters);
	void RefitCommentsAroundSplits(const FSplitCoverage& SplitCoverage);
	[[nodiscard]]
	static bool NeedsRefit(
		const FCommentRecord& Record, const TSet<const UEdGraphNode*>& Resized, const FSplitCoverage& SplitCoverage
	);
	[[nodiscard]]
	FBox2D RefitContent(const FCommentRecord& Record, const FSplitCoverage& SplitCoverage) const;
	[[nodiscard]]
	FBox2D MemberCoverage(const UEdGraphNode& Member, const FSplitCoverage& SplitCoverage) const;

	enum class ETidyPush : uint8
	{
		Unchanged,
		Pushed,
	};
	enum class ETidyVerdict : uint8
	{
		Rebuild,
		Keep,
		NotMeasured,
	};
	struct FTidySectionVerdicts
	{
		TMap<UEdGraphNode*, FVector2D> Pinned;
		TArray<FString> Diagnostics;
		int32 KeptSections = 0;
		int32 PushedSections = 0;
	};
	[[nodiscard]]
	TMap<int32, TSet<UEdGraphNode*>> GroupTidySections() const;
	[[nodiscard]]
	static TOptional<int32> KnotSectionOf(const UEdGraphNode& Knot, const TMap<UEdGraphNode*, int32>& SectionOf);
	void JudgeTidySection(int32 SectionKey, const TSet<UEdGraphNode*>& Members, FTidySectionVerdicts& Verdicts) const;
	[[nodiscard]]
	static TArray<const FAdapterNodeRecord*> AuthoredReadingOrder(TConstArrayView<FAdapterNodeRecord> Records);
	[[nodiscard]]
	FVector2D FirstFreeRowBelow(FVector2D Position, const FVector2D& Size, TConstArrayView<FBox2D> PlacedBoxes) const;
	[[nodiscard]]
	ETidyPush PushApartOverlaps(TConstArrayView<FAdapterNodeRecord> Records, TMap<UEdGraphNode*, FVector2D>& SectionPositions) const;
	[[nodiscard]]
	TArray<FAdapterEdgeRecord> EdgesWithin(const TSet<UEdGraphNode*>& Members) const;
	[[nodiscard]]
	static int32 TidyDefects(const FReadabilityMetrics& Metrics);
	[[nodiscard]]
	static int32 TidyCrossings(const FReadabilityMetrics& Metrics);
	[[nodiscard]]
	static ETidyVerdict TidyVerdictOf(const FReadabilityMetrics& Authored, const FReadabilityMetrics& Planned);
	[[nodiscard]]
	static FString DescribeTidySection(
		int32 SectionKey, int32 NodeCount, const FReadabilityMetrics& Authored, const FReadabilityMetrics& Planned, ETidyVerdict Verdict
	);
	[[nodiscard]]
	bool HasNonCommentInScope() const;
	EStep ReplanAroundKeptSections(FTidySectionVerdicts& Verdicts, int32 SectionCount);

	struct FCommentContent
	{
		FBox2D Bounds = FBox2D(EForceInit::ForceInit);
		TOptional<FVector2D> KeptShift;
		bool bAllKept = false;

		void NoteKept(const FVector2D& Shift);
	};
	enum class ECommentBounds : uint8
	{
		Planned,
		Cyclic,
	};
	ECommentBounds ComputeCommentBounds(int32 CommentIndex);
	[[nodiscard]]
	TOptional<int32> NestedCommentIndexOf(UEdGraphNode& Member) const;
	void AddMemberContent(UEdGraphNode& Member, FCommentContent& Content);
	void AddNestedCommentContent(int32 NestedIndex, FCommentContent& Content);
	void AddMemberNodeContent(UEdGraphNode& Member, FCommentContent& Content) const;
	[[nodiscard]]
	FBox2D KeptFrameBounds(FBox2D Kept, const FBox2D& Fitted, const FBox2D& Content) const;
	FBox2D FinalBounds(const UEdGraphNode& Node) const;
	FBox2D SnapToGrid(FBox2D Box) const;
	TOptional<TMap<UEdGraphNode*, FVector2D>> RebuildFallbackPreferredPositions(
		const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions
	) const;
	TOptional<K2Layout::FGraphSnapshot> SnapshotAtPositions(const TMap<UEdGraphNode*, FVector2D>& Positions) const;
	TOptional<TMap<UEdGraphNode*, FVector2D>> PreferredPositionsFromPlan(
		const K2Layout::FLayoutPlan& Plan, const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions
	) const;
	FFallbackCommentInputs MakeFallbackCommentInputs() const;
	TArray<FFallbackComment> CollectFallbackComments() const;
	TSet<const UEdGraphNode*> CollectFallbackCommentMembers(const UEdGraphNode_Comment& Comment) const;
	FString FindFallbackPhysicalRegression(
		const FFallbackShapeLimits& ShapeLimits,
		const FFallbackCommentGuard& CommentGuard,
		const TMap<UEdGraphNode*, FVector2D>& Positions
	) const;
	bool IsFallbackAdmissible(const FConservativeFallbackResult& Fallback) const;
	bool NeedsFallbackPhysicalCheck(const FConservativeFallbackResult& Fallback) const;
	void ApplyConservativeFallback(const FConservativeFallbackResult& Fallback);
	void AdoptConservativeFallback(const FConservativeFallbackResult& Fallback, FPhysicalWireNodeMetrics FallbackPhysicalWireNodes);
	void ReportAdoptedFallback(const FConservativeFallbackResult& Fallback);
	void ReportRejectedFallback(const FConservativeFallbackResult& Fallback, const FString& FallbackPhysicalRegression);
	TArray<FPlannedReroute> PlanGeneratedLanes(const FRerouteSettings& LaneSettings);
	void AttachPlannedRoutesToReadabilityEdges();
	void MeasureRoutedCandidate();
	void ReportRoutedRegressionWithoutRejecting();
	void ReportSkippedRouting();
	EStep RejectUnsafeRouting(
		const FReadabilityMetrics& PreRoutingReadability, const FPhysicalWireNodeMetrics& PreRoutingPhysicalWireNodes
	);
	void AbsorbEnclosed(
		const UEdGraphNode* Self, const TArray<UEdGraphNode*>& Members, FBox2D& Bounds, TArray<const UEdGraphNode*>& NonMembers
	) const;

	SGraphEditor* const GraphEditor;
	UEdGraph& Graph;
	const FGraphGeometrySnapshot& Geometry;
	const TSet<UEdGraphNode*>& Scope;
	const EK2WireRouting WireRouting;
	const FAbsorbedCommentMembers& AbsorbedMembers;
	const int32 MembershipPass;
	const TMap<UEdGraphNode*, FVector2D>* const TidyPinnedPositions;
	const FGraphFormattingStyle& RequestedStyle;
	const EK2TransactionOwner TransactionOwner;
	bool bTidyKeptDecided{};
	FK2FormatResult Result{};
	FGraphFormattingStyle LoadedStyle{ RequestedStyle };
	bool bTidyFromDocument{};
	const FGraphFormattingStyle& Style{ LoadedStyle };
	TStrongObjectPtr<UFormatterSettings> StyleSettings{
		NewObject<UFormatterSettings>(GetTransientPackage(), NAME_None, RF_Transient)
	};
	const UFormatterSettings& Settings{ *StyleSettings.Get() };
	TSet<UEdGraphNode*> OriginalSelection{};
	TArray<FString> GeneratedRouteKeys{};
	TMap<FString, FValidatedGeneratedRoute> ValidatedGeneratedRoutes{};
	TSet<UEdGraphNode*> ValidatedGeneratedKnots{};
	TArray<FAdapterNodeRecord> NodeRecords{};
	K2Layout::FGraphSnapshot LayoutSnapshot{};
	TMap<const UEdGraphNode*, int32> NodeRecordIndices{};
	TMap<const UEdGraphPin*, FAdapterPinRecord> PinRecords{};
	TMap<FString, UEdGraphNode*> NodesByKey{};
	TArray<FAdapterEdgeRecord> EdgeRecords{};
	TArray<FAuthoredLaneChain> AuthoredLaneChains{};
	TSet<const UEdGraphNode*> AuthoredLaneKnots{};
	TMap<const UEdGraphNode*, int32> AuthoredLaneChainByHead{};
	TMap<const UEdGraphNode*, UEdGraphPin*> AuthoredExecKnotReaders{};
	TArray<FAdapterEdgeRecord> ReadabilityEdgeRecords{};
	TSet<FString> ReadabilityEdgeKeys{};
	TMap<UEdGraphNode*, FVector2D> StationaryReadabilityPositions{};
	TArray<FAdapterNodeRecord> ReadabilityNodeRecords{};
	double GridSize{};
	double LayoutCellSize{};
	bool bPreserveHumanLayout{};
	K2Layout::FLayoutSettings LayoutSettings{};
	bool bDataWirePlaceholders{};
	double LaneRowSpacing{};
	K2Layout::FLayoutPlan LayoutPlan{};
	TMap<FString, TArray<FVector2D>> ExecutionRouteWaypoints{};
	TMap<FString, TArray<FVector2D>> DataRouteWaypoints{};
	bool bFormatsWholeGraph{};
	FVector2D AnchorOffset{};
	TMap<int32, FVector2D> TidyComponentOffsets{};
	TMap<int32, FVector2D> TidyComponentAuthoredTopLeft{};
	TMap<int32, FVector2D> TidyComponentStartOffsets{};
	TMap<int32, UEdGraphNode*> TidyComponentStarts{};
	TMap<int32, int32> TidyComponentJoins{};
	TArray<FPlannedAdapterNode> PlannedNodes{};
	TMap<UEdGraphNode*, int32> PlannedNodeIndices{};
	TMap<int32, FBox2D> ComponentBaseBounds{};
	TMap<int32, TArray<FBox2D>> ComponentNodeBaseBounds{};
	TArray<FBox2D> FixedObstacles{};
	TArray<TPair<const UEdGraphNode*, FBox2D>> StationaryNodes{};
	double PlacementClearance{};
	TArray<int32> ComponentIndices{};
	TMap<int32, double> TidyComponentStartX{};
	TSet<int32> PinnedComponents{};
	TMap<int32, double> ComponentVerticalShifts{};
	TMap<int32, double> ComponentHorizontalShifts{};
	TMap<int32, FBox2D> ResolvedComponentBounds{};
	TMap<UEdGraphNode*, FVector2D> FinalNodePositions{};
	TMap<UEdGraphNode*, FVector2D> PlannedNodeSizes{};
	TMap<UEdGraphNode*, int32> ExecutionRanks{};
	TArray<FNodePositionChange> NodeChanges{};
	ERoutesAvoidOtherBranchPaths RouteSliceLanes{ ERoutesAvoidOtherBranchPaths::Off };
	TMap<const UEdGraphNode*, TArray<int32>> SliceKeys{};
	TMap<const UEdGraphNode*, TArray<int32>> RouteSliceKeys{};
	TArray<FRerouteLane> DocumentLanes{};
	TSet<const UEdGraphNode*> MergeExecKnots{};
	TSet<FString> StaircaseExecEdgeKeys{};
	TMap<UEdGraphNode*, FVector2D> OriginalNodePositions{};
	TMap<UEdGraphNode*, FVector2D> CandidateReadabilityPositions{};
	FReadabilityMetrics OriginalReadability{};
	FPhysicalWireNodeMetrics OriginalPhysicalWireNodes{};
	TOptional<FReadabilityEvaluationContext> ReadabilityContext;
	FCandidateReadabilityEvaluation CandidateEvaluation{};
	FReadabilityMetrics CandidateReadability{};
	FString ReadabilityRegression{};
	FPhysicalWireNodeMetrics CandidatePhysicalWireNodes{};
	bool bUsedConservativeFallback{};
	TArray<FRerouteEdge> RerouteEdges{};
	TArray<FRerouteObstacle> RerouteObstacles{};
	FString PrimaryReadabilityRegression{};
	bool bPrimaryLayoutRejected{};
	TSet<UEdGraphNode_Comment*> AffectedComments{};
	TArray<FCommentRecord> CommentRecords{};
	TMap<UEdGraphNode_Comment*, int32> CommentRecordIndices{};
	TArray<int32> CommentApplicationOrder{};
	bool bKeepAuthoredFrames{};
	TArray<FCommentSplit> CommentSplits{};
	TArray<UEdGraphNode_Comment*> MembershipRewrites{};
	TArray<FCommentBoundsChange> CommentChanges{};
	double CommentPadding{};
	FReroutePlan ReroutePlan{};
	int32 SafetySkippedRerouteWireCount{};
	bool bNodeLayoutAcceptedBeforeRouting{};
	UPackage* GraphPackage{};
	bool bPackageWasDirty{};
	bool bCallerOwnsTransaction{};
	bool bOwnsOutermostTransaction{};
	TOptional<FScopedTransaction> Transaction{};
	FGuid TransactionId{};
	FRerouteResult RerouteResult{};
};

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
	for (int32 PinIndex = 0; PinIndex < AdapterNode.Node->Pins.Num(); ++PinIndex)
	{
		UEdGraphPin* Pin = AdapterNode.Node->Pins[PinIndex];
		if (!IsInputOrOutputPin(Pin)) { continue; }
		const FAdapterPinRecord PinRecord = MakePinRecord(AdapterNode, *Pin, Ordinals.Assign(*Pin, PinIndex));
		PinRecords.Add(Pin, PinRecord);
		LayoutNode.Ports.Add(MakeLayoutPort(PinRecord, *Pin));
	}
}

FAdapterPinRecord FK2GraphFormatter::FFormatRun::MakePinRecord(
	const FAdapterNodeRecord& AdapterNode, const UEdGraphPin& Pin, const FPinOrder& Order
) const
{
	FAdapterPinRecord PinRecord;
	PinRecord.Key = MakeStablePinKey(Pin, Order.PinIndex);
	PinRecord.Offset = ResolvePinOffset(Pin, Geometry, AdapterNode.Size, Order.Direction);
	PinRecord.SemanticOrder = Order.Direction;
	PinRecord.KindOrder = Order.Kind;
	PinRecord.bExecution = IsExecutionPin(Pin);
	PinRecord.bPreferredExecutionPort = IsSpineExecutionPin(Pin);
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

namespace
{
[[nodiscard]]
FVector2D PlannedTopLeftOf(const K2Layout::FLayoutPlan& Plan)
{
	FVector2D TopLeft(DBL_MAX, DBL_MAX);
	for (const K2Layout::FPlannedNodePosition& PlannedNode : Plan.Nodes)
	{
		TopLeft.X = FMath::Min(TopLeft.X, PlannedNode.Position.X);
		TopLeft.Y = FMath::Min(TopLeft.Y, PlannedNode.Position.Y);
	}
	return TopLeft;
}

[[nodiscard]]
bool IsEarlierRoot(const FAdapterNodeRecord& Record, const FAdapterNodeRecord* Current)
{
	if (Current == nullptr) { return true; }
	const FVector2D& Position = Record.OriginalPosition;
	const FVector2D& CurrentPosition = Current->OriginalPosition;
	return Position.Y < CurrentPosition.Y
		|| (Position.Y == CurrentPosition.Y
			&& (Position.X < CurrentPosition.X || (Position.X == CurrentPosition.X && Record.Key < Current->Key)));
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ChooseLayoutAnchor()
{
	const FLayoutAnchors Anchors = CanonicalAnchors();
	bFormatsWholeGraph = ScopeCoversWholeGraph();
	const bool bAnchorAtGraphOrigin = Style.bStartAtGraphOrigin && bFormatsWholeGraph && !bTidyFromDocument;
	AnchorOffset = bPreserveHumanLayout || bAnchorAtGraphOrigin ? FVector2D::ZeroVector
																: Anchors.Authored - Anchors.Planned;
	return EStep::Continue;
}

FVector2D FK2GraphFormatter::FFormatRun::AuthoredTopLeft() const
{
	FVector2D TopLeft(DBL_MAX, DBL_MAX);
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		TopLeft.X = FMath::Min(TopLeft.X, Node.OriginalPosition.X);
		TopLeft.Y = FMath::Min(TopLeft.Y, Node.OriginalPosition.Y);
	}
	if (bPreserveHumanLayout) { return TopLeft; }
	return FVector2D(FMath::GridSnap(TopLeft.X, LayoutCellSize), FMath::GridSnap(TopLeft.Y, LayoutCellSize));
}

const FAdapterNodeRecord* FK2GraphFormatter::FFormatRun::RecordForPlannedNode(const K2Layout::FPlannedNodePosition& PlannedNode) const
{
	UEdGraphNode* const* Node = NodesByKey.Find(PlannedNode.Node.Value);
	const int32* RecordIndex = Node != nullptr ? NodeRecordIndices.Find(*Node) : nullptr;
	return RecordIndex != nullptr ? &NodeRecords[*RecordIndex] : nullptr;
}

FK2GraphFormatter::FFormatRun::FLayoutAnchors FK2GraphFormatter::FFormatRun::CanonicalAnchors() const
{
	FLayoutAnchors Anchors{ AuthoredTopLeft(), PlannedTopLeftOf(LayoutPlan) };
	const FAdapterNodeRecord* FirstRootRecord = nullptr;
	for (const K2Layout::FPlannedNodePosition& PlannedNode : LayoutPlan.Nodes)
	{
		if (PlannedNode.ExecutionRank != 0) { continue; }
		const FAdapterNodeRecord* Record = RecordForPlannedNode(PlannedNode);
		if (Record == nullptr || !IsEarlierRoot(*Record, FirstRootRecord)) { continue; }
		FirstRootRecord = Record;
		Anchors.Authored = FVector2D{
			FMath::GridSnap(Record->OriginalPosition.X, LayoutCellSize),
			FMath::GridSnap(Record->OriginalPosition.Y, LayoutCellSize),
		};
		Anchors.Planned = PlannedNode.Position;
	}
	return Anchors;
}

bool FK2GraphFormatter::FFormatRun::ScopeCoversWholeGraph() const
{
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>() && !FK2RerouteRouter::IsGeneratedRerouteNode(Node)
			&& !Scope.Contains(Node))
		{
			return false;
		}
	}
	return true;
}

namespace
{
constexpr int32 DetachedComponentKeyBase = 1000000;

[[nodiscard]]
int32 RawTidyComponent(const K2Layout::FPlannedNodePosition& LayoutNode, const int32 PlannedIndex)
{ return LayoutNode.ComponentIndex >= 0 ? LayoutNode.ComponentIndex : DetachedComponentKeyBase + PlannedIndex; }

[[nodiscard]]
bool HasAnyLinkedPin(const UEdGraphNode& Node)
{
	return Node.Pins.ContainsByPredicate([](const UEdGraphPin* Pin)
										 { return Pin != nullptr && !Pin->LinkedTo.IsEmpty(); });
}

[[nodiscard]]
bool IsUnwiredLoneNode(const UEdGraphNode& Node, const int32 ComponentSize)
{ return ComponentSize == 1 && !Node.IsA<UK2Node_Knot>() && !HasAnyLinkedPin(Node); }

[[nodiscard]]
double MedianOf(TArray<double>& Values)
{
	Values.Sort();
	const int32 Middle = Values.Num() / 2;
	return Values.Num() % 2 == 1 ? Values[Middle] : 0.5 * (Values[Middle - 1] + Values[Middle]);
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::JoinTidyLoneNodes()
{
	if (!bTidyFromDocument) { return EStep::Continue; }
	const FRawTidyComponents Raw = CollectRawTidyComponents();
	for (const TPair<UEdGraphNode*, int32>& Lone : Raw.ByNode)
	{
		if (!IsUnwiredLoneNode(*Lone.Key, Raw.Sizes.FindChecked(Lone.Value))) { continue; }
		const TSet<int32> Hosts = CommentHostsOf(*Lone.Key, Lone.Value, Raw);
		if (Hosts.Num() == 1) { TidyComponentJoins.Add(Lone.Value, *Hosts.CreateConstIterator()); }
	}
	return EStep::Continue;
}

FRawTidyComponents FK2GraphFormatter::FFormatRun::CollectRawTidyComponents() const
{
	FRawTidyComponents Raw;
	for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
	{
		const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
		UEdGraphNode* const* Node = NodesByKey.Find(LayoutNode.Node.Value);
		if (Node == nullptr || *Node == nullptr) { continue; }
		const int32 Component = RawTidyComponent(LayoutNode, PlannedIndex);
		Raw.ByNode.Add(*Node, Component);
		++Raw.Sizes.FindOrAdd(Component);
	}
	return Raw;
}

TSet<int32> FK2GraphFormatter::FFormatRun::CommentHostsOf(
	const UEdGraphNode& Lone, const int32 LoneComponent, const FRawTidyComponents& Raw
) const
{
	TSet<int32> Hosts;
	for (const TObjectPtr<UEdGraphNode>& GraphNode : Graph.Nodes)
	{
		const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNode.Get());
		if (Comment == nullptr || !IsCommentMember(*Comment, Lone)) { continue; }
		for (const TPair<UEdGraphNode*, int32>& Member : Raw.ByNode)
		{
			if (Member.Value != LoneComponent && !Member.Key->IsA<UK2Node_Knot>()
				&& Raw.Sizes.FindChecked(Member.Value) > 1 && IsCommentMember(*Comment, *Member.Key))
			{
				Hosts.Add(Member.Value);
			}
		}
	}
	return Hosts;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ComputeTidyOffsets()
{
	if (!bTidyFromDocument) { return EStep::Continue; }
	FTidyOffsetSamples Samples = CollectTidyOffsetSamples();
	StoreTidyComponentOffsets(Samples);
	return EStep::Continue;
}

FTidyOffsetSamples FK2GraphFormatter::FFormatRun::CollectTidyOffsetSamples()
{
	FTidyOffsetSamples Samples;
	TMap<int32, const FAdapterNodeRecord*> StartRecords;
	for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
	{
		const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
		const FAdapterNodeRecord* Record = RecordForPlannedNode(LayoutNode);
		if (Record == nullptr) { continue; }
		const int32 Component = TidyComponentOf(LayoutNode, PlannedIndex);
		const FVector2D Offset = Record->OriginalPosition - LayoutNode.Position;
		Samples.X.FindOrAdd(Component).Add(Offset.X);
		Samples.Y.FindOrAdd(Component).Add(Offset.Y);
		ExtendAuthoredTopLeft(Component, Record->OriginalPosition);
		if (!IsUnjoinedTidyRoot(LayoutNode, PlannedIndex, *Record)) { continue; }
		const FAdapterNodeRecord*& Start = StartRecords.FindOrAdd(Component, nullptr);
		if (!IsEarlierRoot(*Record, Start)) { continue; }
		Start = Record;
		TidyComponentStarts.Add(Component, Record->Node);
		TidyComponentStartOffsets.Add(Component, Offset);
	}
	return Samples;
}

void FK2GraphFormatter::FFormatRun::ExtendAuthoredTopLeft(const int32 Component, const FVector2D& Position)
{
	FVector2D& TopLeft = TidyComponentAuthoredTopLeft.FindOrAdd(Component, Position);
	TopLeft = FVector2D(FMath::Min(TopLeft.X, Position.X), FMath::Min(TopLeft.Y, Position.Y));
}

bool FK2GraphFormatter::FFormatRun::IsUnjoinedTidyRoot(
	const K2Layout::FPlannedNodePosition& LayoutNode, const int32 PlannedIndex, const FAdapterNodeRecord& Record
) const
{
	const bool bJoined = TidyComponentOf(LayoutNode, PlannedIndex) != RawTidyComponent(LayoutNode, PlannedIndex);
	return LayoutNode.ExecutionRank == 0 && !Record.Node->IsA<UK2Node_Knot>() && !bJoined;
}

void FK2GraphFormatter::FFormatRun::StoreTidyComponentOffsets(FTidyOffsetSamples& Samples)
{
	for (TPair<int32, TArray<double>>& Pair : Samples.X)
	{
		const FVector2D* StartOffset = TidyComponentStartOffsets.Find(Pair.Key);
		const FVector2D Offset = StartOffset != nullptr
								   ? *StartOffset
								   : FVector2D(MedianOf(Pair.Value), MedianOf(Samples.Y.FindChecked(Pair.Key)));
		TidyComponentOffsets.Add(
			Pair.Key, FVector2D(FMath::GridSnap(Offset.X, LayoutCellSize), FMath::GridSnap(Offset.Y, LayoutCellSize))
		);
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceLayoutNodes()
{
	PlannedNodes.Reserve(LayoutPlan.Nodes.Num());
	for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
	{
		const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
		UEdGraphNode* const* NodePointer = NodesByKey.Find(LayoutNode.Node.Value);
		if (NodePointer == nullptr)
		{
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.Message = TEXT("The K2 layout core returned an unknown stable node key.");
			return EStep::Finished;
		}
		UEdGraphNode* Node = *NodePointer;
		const FAdapterNodeRecord& AdapterNode = NodeRecords[*NodeRecordIndices.Find(Node)];

		FPlannedAdapterNode& PlannedNode = PlannedNodes.AddDefaulted_GetRef();
		PlannedNode.Node = Node;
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
		if (!LayoutNode.SliceKey.IsEmpty())
		{
			PlannedNode.SliceKey.Add(LayoutNode.ComponentIndex);
			PlannedNode.SliceKey.Append(LayoutNode.SliceKey);
		}
		PlannedNodeIndices.Add(Node, PlannedIndex);
		if (PlannedNode.bPreserveAuthoredRerouteChannel) { continue; }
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
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectFixedObstacles()
{
	const TSet<UEdGraphNode*> MovableKnots = MovableGeneratedKnots();
	PlacementClearance = FMath::Max(static_cast<double>(Settings.K2ObstacleClearance), LayoutCellSize);
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* GraphNode = GraphNodePointer.Get();
		if (GraphNode == nullptr || MovesWithFormat(*GraphNode, MovableKnots)) { continue; }
		const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNode);
		if (Comment != nullptr && EnclosesScopeNode(*Comment)) { continue; }
		if (Comment == nullptr) { StationaryNodes.Emplace(GraphNode, ResolveCurrentNodeBounds(*GraphNode, Geometry)); }
		FixedObstacles.Add(InflateBox(ResolveCurrentNodeBounds(*GraphNode, Geometry), PlacementClearance));
	}
	return EStep::Continue;
}

TSet<UEdGraphNode*> FK2GraphFormatter::FFormatRun::MovableGeneratedKnots() const
{
	TSet<UEdGraphNode*> MovableKnots;
	for (const TPair<FString, FValidatedGeneratedRoute>& RoutePair : ValidatedGeneratedRoutes)
	{
		const FValidatedGeneratedRoute& Route = RoutePair.Value;
		const UEdGraphNode* OutputNode = Route.OutputPin != nullptr ? Route.OutputPin->GetOwningNodeUnchecked() : nullptr;
		const UEdGraphNode* InputNode = Route.InputPin != nullptr ? Route.InputPin->GetOwningNodeUnchecked() : nullptr;
		if (!NodeRecordIndices.Contains(OutputNode) || !NodeRecordIndices.Contains(InputNode)) { continue; }
		MovableKnots.Append(Route.Knots);
	}
	return MovableKnots;
}

bool FK2GraphFormatter::FFormatRun::MovesWithFormat(const UEdGraphNode& Node, const TSet<UEdGraphNode*>& MovableKnots) const
{ return ValidatedGeneratedKnots.Contains(&Node) ? MovableKnots.Contains(&Node) : Scope.Contains(&Node); }

bool FK2GraphFormatter::FFormatRun::EnclosesScopeNode(const UEdGraphNode_Comment& Comment) const
{
	return Algo::AnyOf(
		Scope,
		[this, &Comment](const UEdGraphNode* ScopeNode)
		{ return ScopeNode != nullptr && IsCommentMember(Comment, *ScopeNode); }
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::OrderComponents()
{
	ComponentBaseBounds.GetKeys(ComponentIndices);
	ComponentIndices.Sort();
	if (bTidyFromDocument)
	{
		ComponentIndices.StableSort(
			[this](const int32 A, const int32 B)
			{
				const FVector2D* AuthoredA = TidyComponentAuthoredTopLeft.Find(A);
				const FVector2D* AuthoredB = TidyComponentAuthoredTopLeft.Find(B);
				const FVector2D TopLeftA = AuthoredA != nullptr ? *AuthoredA : ComponentBaseBounds.FindChecked(A).Min;
				const FVector2D TopLeftB = AuthoredB != nullptr ? *AuthoredB : ComponentBaseBounds.FindChecked(B).Min;
				return TopLeftA.Y != TopLeftB.Y ? TopLeftA.Y < TopLeftB.Y : TopLeftA.X < TopLeftB.X;
			}
		);
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceTidyKnotNets()
{
	if (!bTidyFromDocument) { return EStep::Continue; }
	const TMap<int32, TArray<UEdGraphNode*>> ComponentNetKnots = GroupKnotNetsByComponent(CollectKnotEdges());
	for (const TPair<int32, TArray<UEdGraphNode*>>& Nets : ComponentNetKnots)
	{
		ReserveKnotNetSpace(Nets.Key, Nets.Value);
	}
	return EStep::Continue;
}

FKnotEdgeMap FK2GraphFormatter::FFormatRun::CollectKnotEdges() const
{
	FKnotEdgeMap KnotEdges;
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		for (UEdGraphNode* Node : { Edge.OutputPin->GetOwningNodeUnchecked(), Edge.InputPin->GetOwningNodeUnchecked() })
		{
			if (Node != nullptr && Node->IsA<UK2Node_Knot>()) { KnotEdges.FindOrAdd(Node).Add(&Edge); }
		}
	}
	return KnotEdges;
}

TMap<int32, TArray<UEdGraphNode*>> FK2GraphFormatter::FFormatRun::GroupKnotNetsByComponent(const FKnotEdgeMap& KnotEdges) const
{
	TMap<int32, TArray<UEdGraphNode*>> ComponentNetKnots;
	TSet<UEdGraphNode*> VisitedKnots;
	for (const TPair<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>& Start : KnotEdges)
	{
		if (VisitedKnots.Contains(Start.Key)) { continue; }
		VisitedKnots.Add(Start.Key);
		const FTidyKnotNet Net = WalkKnotNet(Start.Key, KnotEdges, VisitedKnots);
		const TOptional<int32> Component = TidyNetComponent(Net);
		if (Component.IsSet()) { ComponentNetKnots.FindOrAdd(*Component).Append(Net.Knots); }
	}
	return ComponentNetKnots;
}

FTidyKnotNet FK2GraphFormatter::FFormatRun::WalkKnotNet(
	UEdGraphNode* Start, const FKnotEdgeMap& KnotEdges, TSet<UEdGraphNode*>& VisitedKnots
) const
{
	FKnotNetWalk Walk{ { Start }, VisitedKnots, {} };
	while (!Walk.Pending.IsEmpty())
	{
		UEdGraphNode* Knot = Walk.Pending.Pop(EAllowShrinking::No);
		Walk.Net.Knots.Add(Knot);
		Walk.Net.bOutsidePlan |= IsKnotOutsideTidyPlan(Knot);
		for (const FAdapterEdgeRecord* Edge : KnotEdges.FindChecked(Knot))
		{
			FollowKnotNetEdge(Knot, *Edge, Walk);
		}
	}
	return MoveTemp(Walk.Net);
}

bool FK2GraphFormatter::FFormatRun::IsKnotOutsideTidyPlan(UEdGraphNode* Knot) const
{
	const bool bUnknown = !PlannedNodeIndices.Contains(Knot) && !NodeRecordIndices.Contains(Knot);
	const bool bPinned = TidyPinnedPositions != nullptr && TidyPinnedPositions->Contains(Knot);
	return bUnknown || bPinned;
}

void FK2GraphFormatter::FFormatRun::FollowKnotNetEdge(
	const UEdGraphNode* Knot, const FAdapterEdgeRecord& Edge, FKnotNetWalk& Walk
) const
{
	const bool bKnotIsSource = Edge.OutputPin->GetOwningNodeUnchecked() == Knot;
	const UEdGraphPin* OtherPin = bKnotIsSource ? Edge.InputPin : Edge.OutputPin;
	UEdGraphNode* Other = OtherPin->GetOwningNodeUnchecked();
	if (Other->IsA<UK2Node_Knot>())
	{
		QueueUnvisitedKnot(Other, Walk);
		return;
	}
	const int32* Planned = PlannedNodeIndices.Find(Other);
	if (Planned == nullptr)
	{
		Walk.Net.bOutsidePlan = true;
		return;
	}
	Walk.Net.EndComponents.Add(PlannedNodes[*Planned].ComponentIndex);
}

TOptional<int32> FK2GraphFormatter::FFormatRun::TidyNetComponent(const FTidyKnotNet& Net) const
{
	if (Net.bOutsidePlan || Net.EndComponents.Num() != 1) { return {}; }
	const int32 Component = *Net.EndComponents.CreateConstIterator();
	if (!ComponentBaseBounds.Contains(Component)) { return {}; }
	return Component;
}

void FK2GraphFormatter::FFormatRun::ReserveKnotNetSpace(const int32 Component, const TArray<UEdGraphNode*>& Knots)
{
	const FKnotNetBlock Block = BuildKnotNetBlock(Component, Knots);
	TArray<FRerouteLane> BlockLanes;
	const TSet<const UEdGraphNode*> NoExcludedKnots;
	const FAuthoredKnotNetInputs Inputs{
		EdgeRecords,
		PinRecords,
		Block.Positions,
		Block.Obstacles,
		NoExcludedKnots,
		LayoutCellSize,
		ECurrentPositions::Ignore,
		{},
		nullptr,
		WireCheckShapeOf(Style),
	};
	const TMap<UEdGraphNode*, FVector2D> BlockKnots = PlaceAuthoredKnotNets(Inputs, BlockLanes);
	GrowComponentBounds(Component, BlockKnots);
}

FKnotNetBlock FK2GraphFormatter::FFormatRun::BuildKnotNetBlock(const int32 Component, const TArray<UEdGraphNode*>& Knots) const
{
	FKnotNetBlock Block;
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (PlannedNode.ComponentIndex != Component || PlannedNode.Node->IsA<UK2Node_Knot>()) { continue; }
		Block.Positions.Add(PlannedNode.Node, PlannedNode.Position);
		Block.Obstacles.Add(PlannedNode.Node, MakeNodeBox(PlannedNode.Position, PlannedNode.Size));
	}
	for (UEdGraphNode* Knot : Knots)
	{
		Block.Positions.Add(Knot, KnotStartPosition(Knot));
	}
	return Block;
}

FVector2D FK2GraphFormatter::FFormatRun::KnotStartPosition(UEdGraphNode* Knot) const
{
	const int32* Planned = PlannedNodeIndices.Find(Knot);
	return Planned != nullptr ? PlannedNodes[*Planned].Position
							  : NodeRecords[NodeRecordIndices.FindChecked(Knot)].OriginalPosition;
}

void FK2GraphFormatter::FFormatRun::GrowComponentBounds(const int32 Component, const TMap<UEdGraphNode*, FVector2D>& Knots)
{
	FBox2D& Bounds = ComponentBaseBounds.FindChecked(Component);
	for (const TPair<UEdGraphNode*, FVector2D>& Moved : Knots)
	{
		Bounds += MakeNodeBox(Moved.Value, FVector2D(RerouteKnotWidth, RerouteKnotHeight));
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::FindTidyStarts()
{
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
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		UEdGraphNode* const* Start = TidyComponentStarts.Find(PlannedNode.ComponentIndex);
		if (Start != nullptr && *Start == PlannedNode.Node && IsExecutionStart(*PlannedNode.Node))
		{
			TidyComponentStartX.Add(PlannedNode.ComponentIndex, PlannedNode.Position.X);
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::FindPinnedComponents()
{
	if (TidyPinnedPositions != nullptr)
	{
		for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
		{
			if (TidyPinnedPositions->Contains(PlannedNode.Node)) { PinnedComponents.Add(PlannedNode.ComponentIndex); }
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ResolveComponentCollisions()
{
	for (const int32 ComponentIndex : ComponentIndices)
	{
		const TOptional<FComponentPlacement> Placement = PlaceComponentClear(ComponentIndex);
		if (!Placement.IsSet())
		{
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.Message = TEXT("A formatted component could not be placed clear of fixed graph nodes.");
			return EStep::Finished;
		}
		CommitComponentPlacement(*Placement);
	}
	return EStep::Continue;
}

TOptional<FComponentPlacement> FK2GraphFormatter::FFormatRun::PlaceComponentClear(const int32 ComponentIndex) const
{
	FComponentPlacement Placement;
	Placement.ComponentIndex = ComponentIndex;
	Placement.BaseBounds = ComponentBaseBounds.FindChecked(ComponentIndex);
	for (int32 Pass = 0; Pass < MaximumObstacleResolutionPasses; ++Pass)
	{
		const FComponentPlacementCheck Check = CheckPlacedComponents(Placement, CheckFixedObstacles(Placement));
		if (Check.Outcome == EComponentPlacementCheck::Clear) { return Placement; }
		Placement = NextComponentPlacement(MoveTemp(Placement), Check, LayoutCellSize);
	}
	return {};
}

FComponentPlacementCheck FK2GraphFormatter::FFormatRun::CheckFixedObstacles(const FComponentPlacement& Placement) const
{
	FComponentPlacementCheck Check;
	Check.RequiredVerticalShift = Placement.Shift.Y;
	for (const FBox2D& NodeBaseBounds : ComponentNodeBaseBounds.FindChecked(Placement.ComponentIndex))
	{
		const FBox2D CandidateNode = NodeBaseBounds.ShiftBy(Placement.Shift);
		for (const FBox2D& Obstacle : FixedObstacles)
		{
			if (!HasPositiveAreaIntersection(CandidateNode, Obstacle, ReadabilityEpsilon)) { continue; }
			Check.Block(Obstacle.Max.Y + LayoutCellSize - NodeBaseBounds.Min.Y);
			if (Check.NeedsFirstBlocker(Placement))
			{
				Check.FirstBlocker = DescribeFixedObstacleHit(Obstacle, CandidateNode);
			}
		}
	}
	return Check;
}

FComponentPlacementCheck FK2GraphFormatter::FFormatRun::CheckPlacedComponents(
	const FComponentPlacement& Placement, FComponentPlacementCheck Check
) const
{
	const FBox2D Candidate = Placement.BaseBounds.ShiftBy(Placement.Shift);
	for (const TPair<int32, FBox2D>& Placed : ResolvedComponentBounds)
	{
		if (Placement.IsUnshifted() && ArePinnedComponentsApart(Placement.ComponentIndex, Placed.Key)) { continue; }
		const FBox2D Obstacle = InflateBox(Placed.Value, PlacementClearance);
		if (!HasPositiveAreaIntersection(Candidate, Obstacle, ReadabilityEpsilon)) { continue; }
		Check.Block(Obstacle.Max.Y + LayoutCellSize - Placement.BaseBounds.Min.Y);
		if (const TOptional<double> AlignedShift = BlockerAlignedShift(Placement, Placed.Key))
		{
			Check.AlignTo(Placed.Key, *AlignedShift);
			return Check;
		}
		if (Check.NeedsFirstBlocker(Placement))
		{
			Check.FirstBlocker = DescribeComponentHit(Placed.Key, Obstacle, Candidate);
		}
	}
	return Check;
}

TOptional<double> FK2GraphFormatter::FFormatRun::BlockerAlignedShift(const FComponentPlacement& Placement, const int32 Blocker) const
{
	if (!bTidyFromDocument || Placement.AlignedBlocker != INDEX_NONE) { return {}; }
	const double* OwnStart = TidyComponentStartX.Find(Placement.ComponentIndex);
	const double* BlockerStart = TidyComponentStartX.Find(Blocker);
	if (OwnStart == nullptr || BlockerStart == nullptr) { return {}; }
	return *BlockerStart + ComponentHorizontalShifts.FindRef(Blocker) - *OwnStart;
}

bool FK2GraphFormatter::FFormatRun::ArePinnedComponentsApart(const int32 Component, const int32 Other) const
{
	if (!PinnedComponents.Contains(Component) || !PinnedComponents.Contains(Other)) { return false; }
	const FVector2D OtherShift(ComponentHorizontalShifts.FindRef(Other), ComponentVerticalShifts.FindRef(Other));
	if (!OtherShift.IsZero()) { return false; }
	const TArray<FBox2D>* OtherNodes = ComponentNodeBaseBounds.Find(Other);
	if (OtherNodes == nullptr) { return false; }
	for (const FBox2D& Node : ComponentNodeBaseBounds.FindChecked(Component))
	{
		for (const FBox2D& OtherNode : *OtherNodes)
		{
			if (HasPositiveAreaIntersection(Node, OtherNode, ReadabilityEpsilon)) { return false; }
		}
	}
	return true;
}

void FK2GraphFormatter::FFormatRun::CommitComponentPlacement(const FComponentPlacement& Placement)
{
	ComponentVerticalShifts.Add(Placement.ComponentIndex, Placement.Shift.Y);
	ComponentHorizontalShifts.Add(Placement.ComponentIndex, Placement.Shift.X);
	ResolvedComponentBounds.Add(Placement.ComponentIndex, Placement.BaseBounds.ShiftBy(Placement.Shift));
	if (Placement.Shift.Y > 0.0)
	{
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("Shifted layout component %d downward by %.0f units to avoid fixed nodes (first: %s)."),
				Placement.ComponentIndex,
				Placement.Shift.Y,
				*Placement.FirstBlocker
			)
		);
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyComponentShifts()
{
	const bool bReroutesStayInSlice = !bPreserveHumanLayout
								   && CVarAuthoredReroutesAvoidOtherBranchPaths.GetValueOnAnyThread() != 0;
	RouteSliceLanes = bPreserveHumanLayout ? ERoutesAvoidOtherBranchPaths::Off : ReadRoutesAvoidOtherBranchPaths();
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
		if (bReroutesStayInSlice && !PlannedNode.SliceKey.IsEmpty() && !PlannedNode.Node->IsA<UK2Node_Knot>())
		{
			SliceKeys.Add(PlannedNode.Node, PlannedNode.SliceKey);
		}
		if (AvoidsOtherBranchPaths() && !PlannedNode.SliceKey.IsEmpty() && !PlannedNode.Node->IsA<UK2Node_Knot>())
		{
			RouteSliceKeys.Add(PlannedNode.Node, PlannedNode.SliceKey);
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::AlignPreservedReroutes()
{
	if (bPreserveHumanLayout)
	{
		const TMap<UEdGraphNode*, FVector2D> RerouteAlignments =
			BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, FinalNodePositions);
		for (const TPair<UEdGraphNode*, FVector2D>& Alignment : RerouteAlignments)
		{
			FinalNodePositions.FindChecked(Alignment.Key) = Alignment.Value;
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceLaneChainKnots()
{
	if (AuthoredLaneChains.IsEmpty()) { return EStep::Continue; }
	const TMap<UEdGraphNode*, FBox2D> LaneObstacles = BuildLaneChainObstacles();
	AuthoredLaneChains.Sort([](const FAuthoredLaneChain& Left, const FAuthoredLaneChain& Right)
							{ return Left.Key < Right.Key; });
	const bool bAuthoredLanesNearerSide = CVarAuthoredReroutesMayGoAbove.GetValueOnAnyThread() != 0;
	const TArray<TPair<FBox2D, TArray<FVector2D>>> ChainOtherWires =
		bAuthoredLanesNearerSide ? BuildDirectWireChecks() : TArray<TPair<FBox2D, TArray<FVector2D>>>();
	const FSliceBoxes ChainSlices = BuildSliceBoxes();
	const TArray<FKnotNetBand> ChainBands = BuildCommentBands();
	const FAuthoredLaneChainInputs Inputs{
		AuthoredLaneChains, PinRecords,
		FinalNodePositions, LaneObstacles,
		LayoutCellSize,     GridSize,
		ChainBands,         bAuthoredLanesNearerSide ? &ChainOtherWires : nullptr,
		&ChainSlices,       WireCheckShapeOf(Style),
	};
	ApplyLaneChainKnots(PlaceAuthoredLaneChains(Inputs, FAuthoredLaneChainOutputs{ DocumentLanes, Result.Diagnostics }));
	return EStep::Continue;
}

TMap<UEdGraphNode*, FBox2D> FK2GraphFormatter::FFormatRun::BuildLaneChainObstacles() const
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
	return LaneObstacles;
}

TArray<TPair<FBox2D, TArray<FVector2D>>> FK2GraphFormatter::FFormatRun::BuildDirectWireChecks() const
{
	TArray<TPair<FBox2D, TArray<FVector2D>>> Wires;
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		const TOptional<TArray<FVector2D>> Endpoints = PlannedDirectWireEndpoints(Edge);
		if (!Endpoints.IsSet()) { continue; }
		Wires.Add(MakeCheckedWire(FK2RerouteRouter::BuildCheckPolyline(*Endpoints, WireCheckShapeOf(Style))));
	}
	return Wires;
}

TOptional<TArray<FVector2D>> FK2GraphFormatter::FFormatRun::PlannedDirectWireEndpoints(const FAdapterEdgeRecord& Edge) const
{
	if (Edge.OutputPin == nullptr || Edge.InputPin == nullptr) { return {}; }
	const FVector2D* From = FinalNodePositions.Find(Edge.OutputPin->GetOwningNodeUnchecked());
	const FVector2D* To = FinalNodePositions.Find(Edge.InputPin->GetOwningNodeUnchecked());
	const FAdapterPinRecord* FromPin = PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* ToPin = PinRecords.Find(Edge.InputPin);
	if (From == nullptr || To == nullptr || FromPin == nullptr || ToPin == nullptr) { return {}; }
	return TArray<FVector2D>{ *From + FromPin->Offset, *To + ToPin->Offset };
}

void FK2GraphFormatter::FFormatRun::ApplyLaneChainKnots(const TMap<UEdGraphNode*, FVector2D>& LaneKnots)
{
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

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceExecKnots()
{
	for (const TPair<const UEdGraphNode*, UEdGraphPin*>& ExecKnot : AuthoredExecKnotReaders)
	{
		PlaceExecKnot(*ExecKnot.Key, *ExecKnot.Value);
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::PlaceExecKnot(const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin)
{
	const FAdapterNodeRecord& Record = NodeRecords[NodeRecordIndices.FindChecked(&Knot)];
	FVector2D Start = ExecKnotLaneStart(Knot, ReaderPin).Get(Record.OriginalPosition);
	const TOptional<FVector2D> Merge = ExecMergePosition(Knot, ReaderPin, Start);
	if (Merge.IsSet())
	{
		Start = *Merge;
		MergeExecKnots.Add(&Knot);
	}
	FinalNodePositions.Add(Record.Node, FVector2D(FMath::RoundToDouble(Start.X), FMath::RoundToDouble(Start.Y)));
	PlannedNodeSizes.Add(Record.Node, Record.Size);
}

TOptional<FVector2D> FK2GraphFormatter::FFormatRun::ExecKnotLaneStart(const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin) const
{
	const FVector2D* ReaderPosition = FinalNodePositions.Find(ReaderPin.GetOwningNodeUnchecked());
	const FAdapterPinRecord* ReaderRecord = PinRecords.Find(&ReaderPin);
	if (ReaderPosition == nullptr || ReaderRecord == nullptr) { return {}; }
	const int32 Hops = KnotChainLength(Knot);
	return *ReaderPosition + ReaderRecord->Offset
		 - FVector2D((RerouteKnotWidth + GridSize) * Hops, RerouteKnotHeight * 0.5);
}

TOptional<FVector2D> FK2GraphFormatter::FFormatRun::ExecMergePosition(
	const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin, const FVector2D& Start
) const
{
	const UEdGraphPin* KnotInput = CastChecked<UK2Node_Knot>(&Knot)->GetInputPin();
	const bool bReaderPlaced = FinalNodePositions.Contains(ReaderPin.GetOwningNodeUnchecked());
	if (!bReaderPlaced || KnotInput == nullptr || KnotInput->LinkedTo.Num() <= 1) { return {}; }
	const TOptional<FPinSpan> Sources = SingleSourcePinSpan(*KnotInput);
	if (!Sources.IsSet()) { return {}; }
	const FVector2D Merge = MergeKnotPosition(*Sources, Start.Y);
	const bool bLeftOfLane = Merge.X < Start.X;
	if (!bLeftOfLane || MergeKnotHitsNode(Merge)) { return {}; }
	return Merge;
}

TOptional<FPinSpan> FK2GraphFormatter::FFormatRun::SingleSourcePinSpan(const UEdGraphPin& KnotInput) const
{
	if (KnotInput.LinkedTo[0] == nullptr) { return {}; }
	const UEdGraphNode* SourceNode = KnotInput.LinkedTo[0]->GetOwningNodeUnchecked();
	FPinSpan Span;
	for (const UEdGraphPin* Source : KnotInput.LinkedTo)
	{
		const TOptional<FVector2D> Pin = MergeSourceAnchor(Source, SourceNode);
		if (!Pin.IsSet()) { return {}; }
		Span.Right = FMath::Max(Span.Right, Pin->X);
		Span.Top = FMath::Min(Span.Top, Pin->Y);
		Span.Bottom = FMath::Max(Span.Bottom, Pin->Y);
	}
	return Span;
}

TOptional<FVector2D> FK2GraphFormatter::FFormatRun::MergeSourceAnchor(const UEdGraphPin* Source, const UEdGraphNode* ExpectedNode) const
{
	if (Source == nullptr) { return {}; }
	UEdGraphNode* Node = Source->GetOwningNodeUnchecked();
	const FVector2D* SourcePosition = FinalNodePositions.Find(Node);
	const FAdapterPinRecord* SourcePin = PinRecords.Find(Source);
	if (SourcePosition == nullptr || SourcePin == nullptr) { return {}; }
	if (Node->IsA<UK2Node_Knot>() || Node != ExpectedNode) { return {}; }
	return *SourcePosition + SourcePin->Offset;
}

FVector2D FK2GraphFormatter::FFormatRun::MergeKnotPosition(const FPinSpan& Sources, const double LaneTop) const
{
	const double MergeX = FMath::CeilToDouble((Sources.Right + 2.0 * GridSize) / GridSize) * GridSize;
	const double ReaderRow = LaneTop + RerouteKnotHeight * 0.5;
	const double MergeY =
		FMath::RoundToDouble(FMath::Clamp(ReaderRow, Sources.Top, Sources.Bottom) - RerouteKnotHeight * 0.5);
	return FVector2D(MergeX, MergeY);
}

bool FK2GraphFormatter::FFormatRun::MergeKnotHitsNode(const FVector2D& Merge) const
{
	const FBox2D MergeBox(Merge, Merge + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
	return MergeBoxHitsPlannedNode(MergeBox) || MergeBoxHitsStationaryNode(MergeBox);
}

bool FK2GraphFormatter::FFormatRun::MergeBoxHitsPlannedNode(const FBox2D& MergeBox) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		const FVector2D* Size = Planned.Key != nullptr ? PlannedNodeSizes.Find(Planned.Key) : nullptr;
		if (Size == nullptr || Planned.Key->IsA<UK2Node_Knot>() || Planned.Key->IsA<UEdGraphNode_Comment>())
		{
			continue;
		}
		if (MakeNodeBox(Planned.Value, *Size).Intersect(MergeBox)) { return true; }
	}
	return false;
}

bool FK2GraphFormatter::FFormatRun::MergeBoxHitsStationaryNode(const FBox2D& MergeBox) const
{
	return StationaryNodes.ContainsByPredicate(
		[&MergeBox](const TPair<const UEdGraphNode*, FBox2D>& Stationary)
		{ return !Stationary.Key->IsA<UK2Node_Knot>() && Stationary.Value.Intersect(MergeBox); }
	);
}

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
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("Staircase: '%s' kept its column: a terminal would sit on another one's wire."), *Source.GetName()
			)
		);
		return;
	}
	ApplyStaircase(Source, Placed);
	Result.Diagnostics.Add(
		FString::Printf(TEXT("Staircase: '%s' places %d terminal node(s) on their pin rows."), *Source.GetName(), Groups->Num())
	);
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
		if (Pin == nullptr || Pin->Direction != EGPD_Output || !IsExecutionPin(*Pin) || Pin->LinkedTo.IsEmpty())
		{
			continue;
		}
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
	FStaircaseGroup* Group = Groups.FindByPredicate([&Terminal](const FStaircaseGroup& Candidate)
													{ return Candidate.Reader == Terminal->Reader; });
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
	if (KnotOutput == nullptr || KnotOutput->LinkedTo.Num() != 1 || KnotOutput->LinkedTo[0] == nullptr)
	{
		return false;
	}
	if (KnotOutput->LinkedTo[0]->GetOwningNodeUnchecked()->IsA<UK2Node_Knot>()) { return false; }
	return !Knot.GetInputPin()->LinkedTo.ContainsByPredicate(
		[&Source](const UEdGraphPin* Linked) { return Linked == nullptr || Linked->GetOwningNodeUnchecked() != &Source; }
	);
}

bool FK2GraphFormatter::FFormatRun::IsLinkedOnlyTo(const UEdGraphPin& Pin, const UEdGraphNode& Source, const UEdGraphNode* Knot)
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
{ return FinalNodePositions.FindChecked(&Source).X + PlannedNodeSizes.FindChecked(&Source).X; }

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

bool FK2GraphFormatter::FFormatRun::OverlapsUnplacedNode(const FBox2D& Box, const TMap<UEdGraphNode*, FVector2D>& Placed) const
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

namespace
{
[[nodiscard]]
bool IsSingleLinkKnot(const UK2Node_Knot& Knot)
{
	const UEdGraphPin* Input = Knot.GetInputPin();
	const UEdGraphPin* Output = Knot.GetOutputPin();
	return Input != nullptr && Input->LinkedTo.Num() == 1 && Output != nullptr && Output->LinkedTo.Num() == 1
		&& Output->LinkedTo[0] != nullptr;
}

void ExcludeStackedInputKnotChain(const FAdapterEdgeRecord& Edge, TSet<const UEdGraphNode*>& Excluded)
{
	const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	if (Edge.bExecution || Source == nullptr || !IsStackedInputSource(*Source)) { return; }
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Edge.InputPin->GetOwningNodeUnchecked());
	while (Knot != nullptr && !Excluded.Contains(Knot) && IsSingleLinkKnot(*Knot))
	{
		Excluded.Add(Knot);
		Knot = Cast<UK2Node_Knot>(Knot->GetOutputPin()->LinkedTo[0]->GetOwningNodeUnchecked());
	}
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceKnotNets()
{
	if (bPreserveHumanLayout) { return EStep::Continue; }
	const TSet<const UEdGraphNode*> Excluded = KnotsExcludedFromNets();
	AlignAuthoredRerouteColumns(Excluded);
	const TMap<UEdGraphNode*, FBox2D> NetObstacles = KnotNetObstacles();
	const TArray<FKnotNetBand> NetBands = BuildCommentBands();
	const FSliceBoxes NetSlices = BuildSliceBoxes();
	const FAuthoredKnotNetInputs Inputs{
		EdgeRecords,
		PinRecords,
		FinalNodePositions,
		NetObstacles,
		Excluded,
		LayoutCellSize,
		ECurrentPositions::Respect,
		NetBands,
		&NetSlices,
		WireCheckShapeOf(Style),
	};
	const TMap<UEdGraphNode*, FVector2D> NetKnots = PlaceAuthoredKnotNets(Inputs, DocumentLanes);
	for (const TPair<UEdGraphNode*, FVector2D>& Placed : NetKnots)
	{
		FinalNodePositions.FindChecked(Placed.Key) =
			FVector2D(FMath::RoundToDouble(Placed.Value.X), FMath::RoundToDouble(Placed.Value.Y));
	}
	return EStep::Continue;
}

TSet<const UEdGraphNode*> FK2GraphFormatter::FFormatRun::KnotsExcludedFromNets() const
{
	TSet<const UEdGraphNode*> Excluded = AuthoredLaneKnots;
	Excluded.Append(MergeExecKnots);
	for (const UEdGraphNode* Knot : ValidatedGeneratedKnots)
	{
		Excluded.Add(Knot);
	}
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		ExcludeStackedInputKnotChain(Edge, Excluded);
	}
	return Excluded;
}

void FK2GraphFormatter::FFormatRun::AlignAuthoredRerouteColumns(const TSet<const UEdGraphNode*>& Excluded)
{
	const TMap<UEdGraphNode*, FVector2D> Columns =
		BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, FinalNodePositions);
	for (const TPair<UEdGraphNode*, FVector2D>& Alignment : Columns)
	{
		if (!Excluded.Contains(Alignment.Key)) { FinalNodePositions.FindChecked(Alignment.Key) = Alignment.Value; }
	}
}

TMap<UEdGraphNode*, FBox2D> FK2GraphFormatter::FFormatRun::KnotNetObstacles() const
{
	TMap<UEdGraphNode*, FBox2D> Obstacles;
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Key == nullptr || Planned.Key->IsA<UK2Node_Knot>()) { continue; }
		Obstacles.Add(Planned.Key, MakeNodeBox(Planned.Value, PlannedNodeSizes.FindChecked(Planned.Key)));
	}
	for (const FAdapterNodeRecord& Stationary : ReadabilityNodeRecords)
	{
		const FVector2D* Position = StationaryReadabilityPositions.Find(Stationary.Node);
		if (Position == nullptr || Stationary.Node->IsA<UK2Node_Knot>() || Obstacles.Contains(Stationary.Node))
		{
			continue;
		}
		Obstacles.Add(Stationary.Node, MakeNodeBox(*Position, Stationary.Size));
	}
	return Obstacles;
}

namespace
{
[[nodiscard]]
FString CommentFrameKey(const UEdGraphNode_Comment& Comment)
{ return Comment.NodeGuid.ToString(EGuidFormats::Digits); }

[[nodiscard]]
bool IsInSideShiftRows(const FCommentFrameSideShift& Side, const double Y)
{ return Y >= Side.BandTop && Y <= Side.BandBottom; }
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::SeparateCommentFrames()
{
	if (bPreserveHumanLayout || !bFormatsWholeGraph) { return EStep::Continue; }
	const FCommentFrameSet Frames = CollectCommentFrames();
	constexpr int32 MaximumFrameShifts = 32;
	for (int32 ShiftIndex = 0; ShiftIndex < MaximumFrameShifts; ++ShiftIndex)
	{
		if (SeparateCommentFramesOnce(Frames) == EFrameShift::None) { break; }
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::FCommentFrameSet FK2GraphFormatter::FFormatRun::CollectCommentFrames() const
{
	const TArray<const UEdGraphNode_Comment*> Comments = CommentsInStableOrder(Graph);
	FCommentFrameSet Frames;
	Frames.Nodes = PlannedFrameNodes();
	Frames.Membership = CollectFrameMembership(Comments, Frames.Nodes);
	Frames.UnsplittableKeys = UnsplittableFrameKeys(Comments);
	Frames.Counted = FrameEnclosureCounting(Frames.Nodes);
	Frames.Bands = FrameBands(Frames.Nodes);
	return Frames;
}

TArray<UEdGraphNode*> FK2GraphFormatter::FFormatRun::PlannedFrameNodes() const
{
	TArray<UEdGraphNode*> Nodes;
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Key != nullptr && !Planned.Key->IsA<UEdGraphNode_Comment>() && PlannedNodeSizes.Contains(Planned.Key))
		{
			Nodes.Add(Planned.Key);
		}
	}
	return Nodes;
}

FK2GraphFormatter::FFormatRun::FFrameMembership FK2GraphFormatter::FFormatRun::CollectFrameMembership(
	const TConstArrayView<const UEdGraphNode_Comment*> Comments, const TConstArrayView<UEdGraphNode*> Nodes
) const
{
	FFrameMembership Membership;
	for (const UEdGraphNode_Comment* Comment : Comments)
	{
		const FString Key = CommentFrameKey(*Comment);
		if (!Membership.Members.Contains(Key)) { Membership.Keys.Add(Key); }
		TArray<int32>& Members = Membership.Members.FindOrAdd(Key);
		for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
		{
			const UEdGraphNode* Node = Nodes[NodeIndex];
			if (!ValidatedGeneratedKnots.Contains(Node) && IsCommentMember(*Comment, *Node))
			{
				Members.AddUnique(NodeIndex);
			}
		}
	}
	return Membership;
}

TSet<FString> FK2GraphFormatter::FFormatRun::UnsplittableFrameKeys(const TConstArrayView<const UEdGraphNode_Comment*> Comments) const
{
	TSet<FString> Keys;
	for (const UEdGraphNode_Comment* Comment : Comments)
	{
		for (const UEdGraphNode_Comment* Other : Comments)
		{
			if (Other != Comment && IsCommentMember(*Comment, *Other)) { Keys.Add(CommentFrameKey(*Comment)); }
		}
	}
	return Keys;
}

TArray<EEnclosureCounting> FK2GraphFormatter::FFormatRun::FrameEnclosureCounting(const TConstArrayView<UEdGraphNode*> Nodes) const
{
	TArray<EEnclosureCounting> Counting;
	Counting.Reserve(Nodes.Num());
	for (const UEdGraphNode* Node : Nodes)
	{
		Counting.Add(ValidatedGeneratedKnots.Contains(Node) ? EEnclosureCounting::Ignore : EEnclosureCounting::Count);
	}
	return Counting;
}

FCommentFrameSpacing FK2GraphFormatter::FFormatRun::CommentFrameSpacing() const
{ return FCommentFrameSpacing{ static_cast<double>(Settings.K2CommentPadding), GridSize, LayoutCellSize }; }

TArray<int32> FK2GraphFormatter::FFormatRun::FrameBands(const TConstArrayView<UEdGraphNode*> Nodes) const
{
	TArray<int32> Bands;
	Bands.Reserve(Nodes.Num());
	for (UEdGraphNode* Node : Nodes)
	{
		const int32* PlannedIndex = PlannedNodeIndices.Find(Node);
		Bands.Add(PlannedIndex != nullptr ? PlannedNodes[*PlannedIndex].ComponentIndex : INDEX_NONE);
	}
	return Bands;
}

TArray<FBox2D> FK2GraphFormatter::FFormatRun::PlannedFrameBoxes(const TConstArrayView<UEdGraphNode*> Nodes) const
{
	TArray<FBox2D> Boxes;
	Boxes.Reserve(Nodes.Num());
	for (UEdGraphNode* Node : Nodes)
	{
		Boxes.Add(MakeNodeBox(FinalNodePositions.FindChecked(Node), PlannedNodeSizes.FindChecked(Node)));
	}
	return Boxes;
}

FK2GraphFormatter::FFormatRun::FCommentFrameGroups FK2GraphFormatter::FFormatRun::SliceCommentFrames(
	const FCommentFrameSet& Frames, const TConstArrayView<FBox2D> Boxes
) const
{
	FCommentFrameGroups Groups;
	for (const FString& Key : Frames.Membership.Keys)
	{
		for (TArray<int32>& Slice : SlicesOfFrame(Frames, Key, Boxes))
		{
			Groups.Groups.Add(MoveTemp(Slice));
			Groups.Keys.Add(Key);
		}
	}
	return Groups;
}

TArray<TArray<int32>> FK2GraphFormatter::FFormatRun::SlicesOfFrame(
	const FCommentFrameSet& Frames, const FString& Key, const TConstArrayView<FBox2D> Boxes
) const
{
	const TArray<int32>& Members = Frames.Membership.Members.FindChecked(Key);
	if (Frames.UnsplittableKeys.Contains(Key) || Members.Num() < 2) { return TArray<TArray<int32>>{ Members }; }
	return SplitCommentSlices(Boxes, Frames.Counted, Members, CommentFrameSpacing());
}

FK2GraphFormatter::FFormatRun::EFrameShift FK2GraphFormatter::FFormatRun::SeparateCommentFramesOnce(const FCommentFrameSet& Frames)
{
	const TArray<FBox2D> Boxes = PlannedFrameBoxes(Frames.Nodes);
	const FCommentFrameGroups Groups = SliceCommentFrames(Frames, Boxes);
	const TOptional<FCommentFrameShift> Shift = FindCommentFrameShift(Boxes, Groups.Groups, CommentFrameSpacing());
	if (!Shift.IsSet() || Shift->Delta <= 0.0) { return ShiftFramesSideways(Frames, Boxes, Groups); }
	ShiftFramesDown(Shift->Line, Shift->Delta);
	return EFrameShift::Moved;
}

FK2GraphFormatter::FFormatRun::EFrameShift FK2GraphFormatter::FFormatRun::ShiftFramesSideways(
	const FCommentFrameSet& Frames, const TConstArrayView<FBox2D> Boxes, const FCommentFrameGroups& Groups
)
{
	const TOptional<FCommentFrameSideShift> Side =
		FindCommentFrameSideShift(Boxes, Frames.Bands, Groups.Groups, CommentFrameSpacing());
	if (!Side.IsSet()) { return EFrameShift::None; }
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Comment frames: moved %d node(s) right by %.0f so comment group '%s' clears '%s'."),
			Side->MovedNodes.Num(),
			Side->Delta,
			*Groups.Keys[Side->PushedGroup],
			*Groups.Keys[Side->KeptGroup]
		)
	);
	ShiftFramesRight(Frames.Nodes, *Side);
	return EFrameShift::Moved;
}

void FK2GraphFormatter::FFormatRun::ShiftFramesDown(const double Line, const double Delta)
{
	for (TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Value.Y >= Line) { Planned.Value.Y += Delta; }
	}
	for (FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (PlannedNode.Position.Y >= Line) { PlannedNode.Position.Y += Delta; }
	}
	ShiftLanesDown(Line, Delta);
	ShiftComponentBoundsDown(Line, Delta);
	ForEachExecutionRouteWaypoint(
		[Line, Delta](FVector2D& Waypoint, const double OffsetY)
		{
			if (Waypoint.Y + OffsetY >= Line) { Waypoint.Y += Delta; }
		}
	);
}

void FK2GraphFormatter::FFormatRun::ShiftLanesDown(const double Line, const double Delta)
{
	for (FRerouteLane& Lane : DocumentLanes)
	{
		if (Lane.Y >= Line) { Lane.Y += Delta; }
		for (FVector2D& Point : Lane.Path)
		{
			if (Point.Y >= Line) { Point.Y += Delta; }
		}
	}
}

void FK2GraphFormatter::FFormatRun::ShiftComponentBoundsDown(const double Line, const double Delta)
{
	for (TPair<int32, FBox2D>& Bounds : ResolvedComponentBounds)
	{
		if (Bounds.Value.Min.Y >= Line) { Bounds.Value.Min.Y += Delta; }
		if (Bounds.Value.Max.Y >= Line) { Bounds.Value.Max.Y += Delta; }
	}
}

void FK2GraphFormatter::FFormatRun::ShiftFramesRight(
	const TConstArrayView<UEdGraphNode*> FrameNodes, const FCommentFrameSideShift& Side
)
{
	TSet<const UEdGraphNode*> Moved;
	for (const int32 NodeIndex : Side.MovedNodes)
	{
		UEdGraphNode* Node = FrameNodes[NodeIndex];
		Moved.Add(Node);
		FinalNodePositions.FindChecked(Node).X += Side.Delta;
	}
	for (FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (Moved.Contains(PlannedNode.Node)) { PlannedNode.Position.X += Side.Delta; }
	}
	ShiftLanesRight(Side);
	ShiftComponentBoundsRight(Side);
	ForEachExecutionRouteWaypoint(
		[this, &Side](FVector2D& Waypoint, const double OffsetY)
		{
			if (Waypoint.X + AnchorOffset.X >= Side.Line && IsInSideShiftRows(Side, Waypoint.Y + OffsetY))
			{
				Waypoint.X += Side.Delta;
			}
		}
	);
}

void FK2GraphFormatter::FFormatRun::ShiftLanesRight(const FCommentFrameSideShift& Side)
{
	for (FRerouteLane& Lane : DocumentLanes)
	{
		for (FVector2D& Point : Lane.Path)
		{
			if (IsInSideShiftRows(Side, Point.Y) && Point.X >= Side.Line) { Point.X += Side.Delta; }
		}
		if (!IsInSideShiftRows(Side, Lane.Y)) { continue; }
		if (Lane.Left >= Side.Line) { Lane.Left += Side.Delta; }
		if (Lane.Right >= Side.Line) { Lane.Right += Side.Delta; }
	}
}

void FK2GraphFormatter::FFormatRun::ShiftComponentBoundsRight(const FCommentFrameSideShift& Side)
{
	for (TPair<int32, FBox2D>& Bounds : ResolvedComponentBounds)
	{
		if (Bounds.Value.Max.Y < Side.BandTop || Bounds.Value.Min.Y > Side.BandBottom) { continue; }
		if (Bounds.Value.Min.X >= Side.Line) { Bounds.Value.Min.X += Side.Delta; }
		if (Bounds.Value.Max.X >= Side.Line) { Bounds.Value.Max.X += Side.Delta; }
	}
}

void FK2GraphFormatter::FFormatRun::ForEachExecutionRouteWaypoint(
	const TFunctionRef<void(FVector2D& Waypoint, double OffsetY)> Visit
)
{
	TSet<FString> Visited;
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		TArray<FVector2D>* Waypoints = ExecutionRouteWaypoints.Find(Edge.Key);
		const int32* PlannedIndex = PlannedNodeIndices.Find(Edge.OutputPin->GetOwningNodeUnchecked());
		if (Waypoints == nullptr || PlannedIndex == nullptr || Visited.Contains(Edge.Key)) { continue; }
		Visited.Add(Edge.Key);
		const double OffsetY = AnchorOffset.Y + ComponentVerticalShifts.FindRef(PlannedNodes[*PlannedIndex].ComponentIndex);
		for (FVector2D& Waypoint : *Waypoints)
		{
			Visit(Waypoint, OffsetY);
		}
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlanGeneratedKnots()
{
	FGeneratedRoutePlan Plan;
	for (FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		Edge.PlannedRouteWaypoints.Reset();
		if (!IsPlannableGeneratedTrunk(Edge)) { continue; }
		const TOptional<FEndpointShift> Shift = GeneratedRouteEndpointShift(Edge);
		if (!Shift.IsSet()) { continue; }
		if (PlanGeneratedTrunk(Edge, *Shift, Plan) == EKnotPlan::Conflict) { return FailConflictingGeneratedKnot(); }
		Plan.Waypoints.Add(Edge.Key, Edge.PlannedRouteWaypoints);
	}
	PlanGeneratedTaps(Plan.Waypoints);
	CopyPlannedWaypointsToReadabilityEdges(Plan.Waypoints);
	return EStep::Continue;
}

TOptional<FEndpointShift> FK2GraphFormatter::FFormatRun::GeneratedRouteEndpointShift(const FAdapterEdgeRecord& Edge) const
{
	const TOptional<FVector2D> Output = PinAnchorShift(*Edge.OutputPin);
	const TOptional<FVector2D> Input = PinAnchorShift(*Edge.InputPin);
	if (!Output.IsSet() || !Input.IsSet()) { return {}; }
	return FEndpointShift{ *Output, *Input };
}

TOptional<FVector2D> FK2GraphFormatter::FFormatRun::PinAnchorShift(const UEdGraphPin& Pin) const
{
	UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const int32* NodeIndex = NodeRecordIndices.Find(Node);
	const FAdapterPinRecord* PinRecord = PinRecords.Find(&Pin);
	const FVector2D* FinalPosition = FinalNodePositions.Find(Node);
	if (NodeIndex == nullptr || PinRecord == nullptr || FinalPosition == nullptr) { return {}; }
	const FVector2D OriginalAnchor = NodeRecords[*NodeIndex].OriginalPosition + PinRecord->Offset;
	return *FinalPosition + PinRecord->Offset - OriginalAnchor;
}

EKnotPlan FK2GraphFormatter::FFormatRun::PlanGeneratedTrunk(
	FAdapterEdgeRecord& Edge, const FEndpointShift& Shift, FGeneratedRoutePlan& Plan
)
{
	Edge.PlannedRouteWaypoints.Reserve(Edge.ExistingGeneratedKnots.Num());
	for (int32 KnotIndex = 0; KnotIndex < Edge.ExistingGeneratedKnots.Num(); ++KnotIndex)
	{
		const FPlannedKnot Knot = PlanGeneratedKnot(Edge, Shift, KnotIndex);
		if (ClaimGeneratedKnot(Edge.ExistingGeneratedKnots[KnotIndex], Knot.TopLeft, Plan) == EKnotPlan::Conflict)
		{
			return EKnotPlan::Conflict;
		}
		Edge.PlannedRouteWaypoints.Add(Knot.Center);
	}
	return EKnotPlan::Planned;
}

FPlannedKnot FK2GraphFormatter::FFormatRun::PlanGeneratedKnot(
	const FAdapterEdgeRecord& Edge, const FEndpointShift& Shift, const int32 KnotIndex
) const
{
	const UEdGraphNode* Knot = Edge.ExistingGeneratedKnots[KnotIndex];
	const FVector2D OriginalKnotTopLeft(static_cast<double>(Knot->NodePosX), static_cast<double>(Knot->NodePosY));
	const FVector2D CenterOffset = Edge.ExistingRouteWaypoints[KnotIndex] - OriginalKnotTopLeft;
	const double Alpha = static_cast<double>(KnotIndex + 1) / static_cast<double>(Edge.ExistingGeneratedKnots.Num() + 1);
	const FVector2D InterpolatedDelta = FMath::Lerp(Shift.Output, Shift.Input, Alpha);
	const FVector2D SnappedDelta(
		FMath::GridSnap(InterpolatedDelta.X, GridSize), FMath::GridSnap(InterpolatedDelta.Y, GridSize)
	);
	const FVector2D UnroundedKnotTopLeft = Edge.ExistingRouteWaypoints[KnotIndex] + SnappedDelta - CenterOffset;
	const FVector2D PlannedKnotTopLeft{
		static_cast<double>(FMath::RoundToInt(UnroundedKnotTopLeft.X)),
		static_cast<double>(FMath::RoundToInt(UnroundedKnotTopLeft.Y)),
	};
	return FPlannedKnot{ PlannedKnotTopLeft, PlannedKnotTopLeft + CenterOffset };
}

EKnotPlan FK2GraphFormatter::FFormatRun::ClaimGeneratedKnot(UEdGraphNode* Knot, const FVector2D& TopLeft, FGeneratedRoutePlan& Plan)
{
	if (const FVector2D* ExistingPosition = Plan.KnotPositions.Find(Knot))
	{
		return ExistingPosition->Equals(TopLeft) ? EKnotPlan::Planned : EKnotPlan::Conflict;
	}
	Plan.KnotPositions.Add(Knot, TopLeft);
	FinalNodePositions.Add(Knot, TopLeft);
	PlannedNodeSizes.Add(Knot, ResolveNodeSize(*Knot, Geometry));
	return EKnotPlan::Planned;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::FailConflictingGeneratedKnot()
{
	Result.Status = EK2FormatStatus::LayoutFailed;
	Result.Message = TEXT("A generated reroute node belonged to conflicting logical routes; no graph state was changed.");
	return EStep::Finished;
}

void FK2GraphFormatter::FFormatRun::PlanGeneratedTaps(TMap<FString, TArray<FVector2D>>& Waypoints)
{
	for (FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		if (Edge.TapOfKey.IsEmpty() || !Edge.bExistingGeneratedRoute) { continue; }
		const TArray<FVector2D>* Trunk = Waypoints.Find(Edge.TapOfKey);
		if (Trunk == nullptr || Trunk->Num() < Edge.ExistingGeneratedKnots.Num()) { continue; }
		Edge.PlannedRouteWaypoints.Append(Trunk->GetData(), Edge.ExistingGeneratedKnots.Num());
		Waypoints.Add(Edge.Key, Edge.PlannedRouteWaypoints);
	}
}

void FK2GraphFormatter::FFormatRun::CopyPlannedWaypointsToReadabilityEdges(const TMap<FString, TArray<FVector2D>>& Waypoints)
{
	for (FAdapterEdgeRecord& ReadabilityEdge : ReadabilityEdgeRecords)
	{
		if (const TArray<FVector2D>* PlannedWaypoints = Waypoints.Find(ReadabilityEdge.Key))
		{
			ReadabilityEdge.PlannedRouteWaypoints = *PlannedWaypoints;
		}
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectCandidatePositions()
{
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Key != nullptr) { Result.PrimaryCandidatePositions.Add(Planned.Key->GetFName(), Planned.Value); }
	}
	OriginalNodePositions.Reserve(NodeRecords.Num() + StationaryReadabilityPositions.Num());
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		OriginalNodePositions.Add(Node.Node, Node.OriginalPosition);
	}
	CandidateReadabilityPositions = FinalNodePositions;
	for (const TPair<UEdGraphNode*, FVector2D>& StationaryPosition : StationaryReadabilityPositions)
	{
		OriginalNodePositions.Add(StationaryPosition.Key, StationaryPosition.Value);
		if (!CandidateReadabilityPositions.Contains(StationaryPosition.Key))
		{
			CandidateReadabilityPositions.Add(StationaryPosition.Key, StationaryPosition.Value);
		}
	}
	return EStep::Continue;
}

namespace
{
[[nodiscard]]
FVector2D ShiftForPinnedNode(const UEdGraphNode& Node, const TMap<UEdGraphNode*, FVector2D>& BlockShifts)
{
	if (const FVector2D* Shift = BlockShifts.Find(&Node)) { return *Shift; }
	for (const UEdGraphPin* GraphPin : Node.Pins)
	{
		if (GraphPin == nullptr) { continue; }
		for (const UEdGraphPin* Linked : GraphPin->LinkedTo)
		{
			if (Linked == nullptr) { continue; }
			if (const FVector2D* Shift = BlockShifts.Find(Linked->GetOwningNodeUnchecked())) { return *Shift; }
		}
	}
	return FVector2D::ZeroVector;
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyTidyPins()
{
	if (TidyPinnedPositions == nullptr || TidyPinnedPositions->IsEmpty()) { return EStep::Continue; }
	const TMap<UEdGraphNode*, FVector2D> BlockShifts = PinnedBlockShifts();
	for (const TPair<UEdGraphNode*, FVector2D>& Pin : *TidyPinnedPositions)
	{
		FVector2D* Final = FinalNodePositions.Find(Pin.Key);
		if (Final != nullptr) { *Final = Pin.Value + ShiftForPinnedNode(*Pin.Key, BlockShifts); }
	}
	DropRoutesTouchingPinnedNodes();
	CandidateReadabilityPositions = FinalNodePositions;
	for (const TPair<UEdGraphNode*, FVector2D>& StationaryPosition : StationaryReadabilityPositions)
	{
		CandidateReadabilityPositions.FindOrAdd(StationaryPosition.Key, StationaryPosition.Value);
	}
	return EStep::Continue;
}

TMap<UEdGraphNode*, FVector2D> FK2GraphFormatter::FFormatRun::PinnedBlockShifts() const
{
	TMap<UEdGraphNode*, FVector2D> BlockShifts;
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (!TidyPinnedPositions->Contains(PlannedNode.Node)) { continue; }
		const FVector2D Shift(
			ComponentHorizontalShifts.FindRef(PlannedNode.ComponentIndex),
			ComponentVerticalShifts.FindRef(PlannedNode.ComponentIndex)
		);
		BlockShifts.Add(PlannedNode.Node, Shift);
	}
	return BlockShifts;
}

void FK2GraphFormatter::FFormatRun::DropRoutesTouchingPinnedNodes()
{
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		if (TidyPinnedPositions->Contains(Edge.OutputPin->GetOwningNodeUnchecked())
			|| TidyPinnedPositions->Contains(Edge.InputPin->GetOwningNodeUnchecked()))
		{
			ExecutionRouteWaypoints.Remove(Edge.Key);
		}
	}
}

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

TOptional<int32> FK2GraphFormatter::FFormatRun::KnotSectionOf(const UEdGraphNode& Knot, const TMap<UEdGraphNode*, int32>& SectionOf)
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
		NodeRecords.FilterByPredicate([&Members](const FAdapterNodeRecord& Record)
									  { return Members.Contains(Record.Node); });
	TMap<UEdGraphNode*, FVector2D> SectionPositions = OriginalNodePositions;
	const ETidyPush Push = PushApartOverlaps(SectionRecords, SectionPositions);
	const TArray<FAdapterEdgeRecord> SectionEdges = EdgesWithin(Members);
	const FReadabilityLimits Limits = LimitsFor(ReadabilityRules(), EWirePaths::Current);
	const FReadabilityMetrics Authored =
		MeasureReadability({ SectionRecords, SectionEdges, PinRecords, SectionPositions }, Limits);
	const FReadabilityMetrics Planned =
		MeasureReadability({ SectionRecords, SectionEdges, PinRecords, CandidateReadabilityPositions }, Limits);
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
	{ return HasPositiveAreaIntersection(MakeNodeBox(Position, Size), Other, ReadabilityEpsilon); };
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
{ return Metrics.ExecutionWireCrossingCount + Metrics.DataWireCrossingCount; }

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
							 : Verdict == ETidyVerdict::Rebuild     ? TEXT("rebuild")
																	: TEXT("keep");
	return FString::Printf(
		TEXT(
			"Tidy from Document: section %d (%d nodes) authored defects %d (overlap %d, backward %d, bent %d, under "
			"%d) "
			"crossings %d; document defects %d (overlap %d, backward %d, bent %d, under %d) crossings %d; %s."
		),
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

FReadabilityRules FK2GraphFormatter::FFormatRun::ReadabilityRules() const
{
	return {
		Settings.K2RoutingPlanningWorkBudget,
		LayoutCellSize,
		bPreserveHumanLayout ? ELayoutIntent::PreserveHuman : ELayoutIntent::Canonical,
		WireCheckShapeOf(Style),
	};
}

FPhysicalWireNodeMetrics FK2GraphFormatter::FFormatRun::MeasurePhysicalWires(
	const TMap<UEdGraphNode*, FVector2D>& Positions, const TMap<FString, TArray<FVector2D>>* PlannedRouteOverrides
) const
{
	const FReadabilityRules Rules = ReadabilityRules();
	return MeasurePhysicalWireNodeIntersections(
		Graph, Geometry, Positions, Rules.WireCheckShape, Rules.WorkBudget, PlannedRouteOverrides
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::MeasureCandidate()
{
	const FReadabilityRules Rules = ReadabilityRules();
	OriginalReadability = MeasureReadability(
		{ ReadabilityNodeRecords, ReadabilityEdgeRecords, PinRecords, OriginalNodePositions },
		LimitsFor(Rules, EWirePaths::Current)
	);
	OriginalPhysicalWireNodes = MeasurePhysicalWires(OriginalNodePositions);
	ReadabilityContext.Emplace(
		FReadabilityEvaluationContext{
			ReadabilityNodeRecords,
			NodeRecords,
			ReadabilityEdgeRecords,
			PinRecords,
			OriginalNodePositions,
			OriginalReadability,
			Rules,
		}
	);
	CandidateEvaluation =
		EvaluateReadabilityCandidate((*ReadabilityContext), CandidateReadabilityPositions, EWirePaths::Planned);
	CandidateReadability = CandidateEvaluation.Metrics;
	ReadabilityRegression = CandidateEvaluation.Regression;
	CandidatePhysicalWireNodes = MeasurePhysicalWires(CandidateReadabilityPositions);
	if (const FString PhysicalRegression =
			FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, CandidatePhysicalWireNodes);
		!PhysicalRegression.IsEmpty())
	{
		ReadabilityRegression = PhysicalRegression;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportCandidateAnalysis()
{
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
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportPrimaryRegression()
{
	bUsedConservativeFallback = false;
	if (!bPreserveHumanLayout && !ReadabilityRegression.IsEmpty())
	{
		Result.Diagnostics.Add(FString::Printf(TEXT("Report: compared with the authored graph, %s."), *ReadabilityRegression));
		ReadabilityRegression.Reset();
	}
	PrimaryReadabilityRegression = ReadabilityRegression;
	bPrimaryLayoutRejected = !PrimaryReadabilityRegression.IsEmpty();
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::TryConservativeFallback()
{
	if (!bPrimaryLayoutRejected) { return EStep::Continue; }
	const FFallbackShapeLimits ShapeLimits = BuildFallbackShapeLimits(
		NodeRecords, EdgeRecords, PinRecords, OriginalNodePositions, CandidateReadabilityPositions, LayoutCellSize
	);
	const FFallbackCommentGuard CommentGuard(MakeFallbackCommentInputs(), CollectFallbackComments(), OriginalNodePositions);
	const FConservativeFallbackResult Fallback = BuildConvergedConservativeFallback(
		(*ReadabilityContext),
		EdgeRecords,
		CandidateReadabilityPositions,
		[this](const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions)
		{ return RebuildFallbackPreferredPositions(AcceptedPositions); },
		[this, &ShapeLimits, &CommentGuard](const TMap<UEdGraphNode*, FVector2D>& Positions)
		{ return FindFallbackPhysicalRegression(ShapeLimits, CommentGuard, Positions); }
	);
	ApplyConservativeFallback(Fallback);
	return EStep::Continue;
}

TOptional<TMap<UEdGraphNode*, FVector2D>> FK2GraphFormatter::FFormatRun::RebuildFallbackPreferredPositions(
	const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions
) const
{
	const TOptional<K2Layout::FGraphSnapshot> RefinedSnapshot = SnapshotAtPositions(AcceptedPositions);
	if (!RefinedSnapshot.IsSet()) { return {}; }
	const K2Layout::FLayoutPlan RefinedPlan = K2Layout::BuildLayout(*RefinedSnapshot, LayoutSettings);
	if (RefinedPlan.HasErrors() || RefinedPlan.Nodes.Num() != RefinedSnapshot->Nodes.Num()) { return {}; }
	TOptional<TMap<UEdGraphNode*, FVector2D>> PreferredPositions =
		PreferredPositionsFromPlan(RefinedPlan, AcceptedPositions);
	if (!PreferredPositions.IsSet()) { return {}; }
	const TMap<UEdGraphNode*, FVector2D> RerouteAlignments =
		BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, *PreferredPositions);
	for (const TPair<UEdGraphNode*, FVector2D>& Alignment : RerouteAlignments)
	{
		PreferredPositions->FindOrAdd(Alignment.Key) = Alignment.Value;
	}
	return PreferredPositions;
}

TOptional<K2Layout::FGraphSnapshot> FK2GraphFormatter::FFormatRun::SnapshotAtPositions(
	const TMap<UEdGraphNode*, FVector2D>& Positions
) const
{
	K2Layout::FGraphSnapshot Snapshot = LayoutSnapshot;
	for (K2Layout::FNodeSnapshot& Node : Snapshot.Nodes)
	{
		UEdGraphNode* const* GraphNode = NodesByKey.Find(Node.Key.Value);
		const FVector2D* Position = GraphNode != nullptr ? Positions.Find(*GraphNode) : nullptr;
		if (Position == nullptr) { return {}; }
		Node.OriginalPosition = *Position;
		Node.bHasOriginalPosition = true;
	}
	return Snapshot;
}

TOptional<TMap<UEdGraphNode*, FVector2D>> FK2GraphFormatter::FFormatRun::PreferredPositionsFromPlan(
	const K2Layout::FLayoutPlan& Plan, const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions
) const
{
	TMap<UEdGraphNode*, FVector2D> PreferredPositions = AcceptedPositions;
	for (const K2Layout::FPlannedNodePosition& PlannedNode : Plan.Nodes)
	{
		UEdGraphNode* const* GraphNode = NodesByKey.Find(PlannedNode.Node.Value);
		if (GraphNode == nullptr) { return {}; }
		if ((*GraphNode)->IsA<UK2Node_Knot>()) { continue; }
		PreferredPositions.FindOrAdd(*GraphNode) = FVector2D{
			static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X)),
			static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y)),
		};
	}
	return PreferredPositions;
}

FFallbackCommentInputs FK2GraphFormatter::FFormatRun::MakeFallbackCommentInputs() const
{
	TMap<const UEdGraphNode*, FVector2D> NodeSizes;
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		NodeSizes.Add(Node.Node, Node.Size);
	}
	return FFallbackCommentInputs{
		Graph,
		Geometry,
		ValidatedGeneratedKnots,
		MoveTemp(NodeSizes),
		static_cast<double>(Settings.K2CommentPadding),
		GridSize,
	};
}

TArray<FFallbackComment> FK2GraphFormatter::FFormatRun::CollectFallbackComments() const
{
	TArray<FFallbackComment> Comments;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get());
		if (Comment == nullptr) { continue; }
		FFallbackComment& Record = Comments.AddDefaulted_GetRef();
		Record.Comment = Comment;
		Record.OriginalBounds = ResolveCurrentNodeBounds(*Comment, Geometry);
		Record.Members = CollectFallbackCommentMembers(*Comment);
	}
	Comments.Sort(
		[](const FFallbackComment& Left, const FFallbackComment& Right)
		{
			const double LeftArea = Left.OriginalBounds.GetArea();
			const double RightArea = Right.OriginalBounds.GetArea();
			return LeftArea != RightArea ? LeftArea < RightArea : Left.Comment->GetName() < Right.Comment->GetName();
		}
	);
	return Comments;
}

TSet<const UEdGraphNode*> FK2GraphFormatter::FFormatRun::CollectFallbackCommentMembers(const UEdGraphNode_Comment& Comment) const
{
	TSet<const UEdGraphNode*> Members;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Candidate = Pointer.Get();
		if (Candidate != nullptr && !ValidatedGeneratedKnots.Contains(Candidate) && IsCommentMember(Comment, *Candidate))
		{
			Members.Add(Candidate);
		}
	}
	return Members;
}

FString FK2GraphFormatter::FFormatRun::FindFallbackPhysicalRegression(
	const FFallbackShapeLimits& ShapeLimits,
	const FFallbackCommentGuard& CommentGuard,
	const TMap<UEdGraphNode*, FVector2D>& Positions
) const
{
	if (FString ShapeRegression = FindFallbackShapeRegression(ShapeLimits, NodeRecords, EdgeRecords, PinRecords, Positions);
		!ShapeRegression.IsEmpty())
	{
		return ShapeRegression;
	}
	if (FString CommentRegression = CommentGuard.FindNewViolation(Positions); !CommentRegression.IsEmpty())
	{
		return CommentRegression;
	}
	return FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, MeasurePhysicalWires(Positions));
}

bool FK2GraphFormatter::FFormatRun::IsFallbackAdmissible(const FConservativeFallbackResult& Fallback) const
{ return !Style.bRequireStableResult || Fallback.bReachedFixedPoint; }

bool FK2GraphFormatter::FFormatRun::NeedsFallbackPhysicalCheck(const FConservativeFallbackResult& Fallback) const
{
	const bool bChangesWires = Fallback.MovedNodeCount > 0 || RoutesWires();
	return bChangesWires && !Fallback.Readability.bWorkBudgetExhausted && IsFallbackAdmissible(Fallback);
}

void FK2GraphFormatter::FFormatRun::ApplyConservativeFallback(const FConservativeFallbackResult& Fallback)
{
	Result.FallbackEvaluatedStepCount = Fallback.EvaluatedStepCount;
	FPhysicalWireNodeMetrics FallbackPhysicalWireNodes = OriginalPhysicalWireNodes;
	FString FallbackPhysicalRegression;
	if (NeedsFallbackPhysicalCheck(Fallback))
	{
		FallbackPhysicalWireNodes = MeasurePhysicalWires(Fallback.Positions);
		FallbackPhysicalRegression = FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, FallbackPhysicalWireNodes);
	}
	const bool bAcceptable = !Fallback.Readability.bWorkBudgetExhausted && IsFallbackAdmissible(Fallback)
						  && FallbackPhysicalRegression.IsEmpty();
	if (bAcceptable)
	{
		Result.ConservativeFallback = EK2FallbackOutcome::Adopted;
		AdoptConservativeFallback(Fallback, MoveTemp(FallbackPhysicalWireNodes));
		return;
	}
	Result.ConservativeFallback = RejectedFallbackOutcome(Fallback);
	ReportRejectedFallback(Fallback, FallbackPhysicalRegression);
}

void FK2GraphFormatter::FFormatRun::AdoptConservativeFallback(
	const FConservativeFallbackResult& Fallback, FPhysicalWireNodeMetrics FallbackPhysicalWireNodes
)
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
	ReportAdoptedFallback(Fallback);
}

void FK2GraphFormatter::FFormatRun::ReportAdoptedFallback(const FConservativeFallbackResult& Fallback)
{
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

void FK2GraphFormatter::FFormatRun::ReportRejectedFallback(
	const FConservativeFallbackResult& Fallback, const FString& FallbackPhysicalRegression
)
{
	if (!FallbackPhysicalRegression.IsEmpty())
	{
		Result.Diagnostics.Append(Fallback.Diagnostics);
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("The physical graph safety oracle rejected the conservative fallback because %s."), *FallbackPhysicalRegression
			)
		);
		return;
	}
	if (Fallback.Readability.bWorkBudgetExhausted)
	{
		Result.Diagnostics.Append(Fallback.Diagnostics);
		Result.Diagnostics.Add(
			TEXT("The conservative fallback ran out of work budget before it settled, so it was not applied.")
		);
		return;
	}
	if (IsFallbackAdmissible(Fallback)) { return; }
	Result.Diagnostics.Append(Fallback.Diagnostics);
	Result.Diagnostics.Add(
		TEXT("The project style requires a one-click fixed point, so the unstable partial layout was not applied.")
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RejectUnsafeLayout()
{
	if (!ReadabilityRegression.IsEmpty() && !RoutesWires())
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
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectNodeChanges()
{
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
	NodeChanges.Sort([this](const FNodePositionChange& Left, const FNodePositionChange& Right)
					 { return MakeStableNodeKey(Graph, *Left.Node) < MakeStableNodeKey(Graph, *Right.Node); });
	return EStep::Continue;
}

// WHY: in a partial selection an unselected comment keeps its rectangle, even when it encloses selected nodes;
// ReportMembersLeavingUnselectedComments names each selected member that ends outside it. Comments inside a
// selected comment count as selected.
FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectAffectedComments()
{
	const ECommentReach Reach = bFormatsWholeGraph ? ECommentReach::Ancestors : ECommentReach::Descendants;
	TSet<UEdGraphNode*> AffectedNodes = Scope;
	bool bDiscoveredComment = false;
	do
	{
		bDiscoveredComment = false;
		for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
		{
			UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNodePointer.Get());
			if (Comment == nullptr || AffectedComments.Contains(Comment)) { continue; }
			if (!Scope.Contains(Comment) && !IsReachedFromAffected(*Comment, AffectedNodes, Reach)) { continue; }

			AffectedComments.Add(Comment);
			AffectedNodes.Add(Comment);
			bDiscoveredComment = true;
		}
	}
	while (bDiscoveredComment);
	return EStep::Continue;
}

bool FK2GraphFormatter::FFormatRun::IsReachedFromAffected(
	const UEdGraphNode_Comment& Comment, const TSet<UEdGraphNode*>& AffectedNodes, const ECommentReach Reach
) const
{
	if (Reach == ECommentReach::Descendants)
	{
		for (const UEdGraphNode_Comment* Affected : AffectedComments)
		{
			if (IsCommentMember(*Affected, Comment)) { return true; }
		}
		return false;
	}
	for (const UEdGraphNode* AffectedNode : AffectedNodes)
	{
		if (AffectedNode != nullptr && IsCommentMember(Comment, *AffectedNode)) { return true; }
	}
	return false;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BuildCommentRecords()
{
	CommentRecords.Reserve(AffectedComments.Num());
	for (UEdGraphNode_Comment* Comment : AffectedComments)
	{
		FCommentRecord& Record = CommentRecords.AddDefaulted_GetRef();
		Record.Comment = Comment;
		Record.Key = MakeStableNodeKey(Graph, *Comment);
		Record.OriginalBounds = ResolveCurrentNodeBounds(*Comment, Geometry);
	}
	CommentRecords.Sort([](const FCommentRecord& Left, const FCommentRecord& Right) { return Left.Key < Right.Key; });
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
				MemberSet.Add(Candidate);
			}
		}
		CommentRecord.Members = MemberSet.Array();
		CommentRecord.Members.Sort([this](const UEdGraphNode& Left, const UEdGraphNode& Right)
								   { return MakeStableNodeKey(Graph, Left) < MakeStableNodeKey(Graph, Right); });
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlanCommentBounds()
{
	bKeepAuthoredFrames = TidyPinnedPositions != nullptr && !TidyPinnedPositions->IsEmpty()
					   && CVarPreserveLayoutKeepsCommentEdges.GetValueOnGameThread() != 0;
	for (int32 CommentIndex = 0; CommentIndex < CommentRecords.Num(); ++CommentIndex)
	{
		ComputeCommentBounds(CommentIndex);
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::SplitComments()
{
	if (bPreserveHumanLayout) { return EStep::Continue; }
	const FSplitCandidates Candidates = CollectSplitCandidates();
	FSplitCoverage SplitCoverage;
	for (FCommentRecord& Record : CommentRecords)
	{
		TOptional<FCommentClusters> Clusters = SplitRecord(Record, Candidates);
		if (Clusters.IsSet()) { ApplyCommentSplit(Record, MoveTemp(Clusters.GetValue()), SplitCoverage); }
	}
	RefitCommentsAroundSplits(SplitCoverage);
	return EStep::Continue;
}

FBox2D FK2GraphFormatter::FFormatRun::PlannedNodeBox(const UEdGraphNode& Node) const
{
	const FVector2D* Position = FinalNodePositions.Find(&Node);
	const FVector2D* Size = PlannedNodeSizes.Find(&Node);
	return Position != nullptr && Size != nullptr ? MakeNodeBox(*Position, *Size)
												  : ResolveCurrentNodeBounds(Node, Geometry);
}

FK2GraphFormatter::FFormatRun::FSplitCandidates FK2GraphFormatter::FFormatRun::CollectSplitCandidates() const
{
	FSplitCandidates Candidates;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Candidate = Pointer.Get();
		if (Candidate == nullptr) { continue; }
		Candidates.Indices.Add(Candidate, Candidates.Nodes.Add(Candidate));
		Candidates.Boxes.Add(PlannedNodeBox(*Candidate));
		const bool bCounted = !Candidate->IsA<UEdGraphNode_Comment>() && !ValidatedGeneratedKnots.Contains(Candidate);
		Candidates.Counted.Add(bCounted ? EEnclosureCounting::Count : EEnclosureCounting::Ignore);
	}
	return Candidates;
}

TOptional<FK2GraphFormatter::FFormatRun::FCommentClusters> FK2GraphFormatter::FFormatRun::SplitRecord(
	const FCommentRecord& Record, const FSplitCandidates& Candidates
) const
{
	if (Record.Members.Num() < 2 || Record.KeptBlockShift.IsSet() || !IsSplittableRecord(Record, Candidates))
	{
		return {};
	}
	const TArray<TArray<int32>> Slices = SplitCommentSlices(
		Candidates.Boxes, Candidates.Counted, MemberIndicesOf(Record, Candidates), CommentFrameSpacing()
	);
	if (Slices.Num() < 2) { return {}; }
	FCommentClusters Clusters = ClustersOfSlices(Slices, Candidates.Nodes);
	Clusters.WholeEnclosed = CountEnclosedNonMembers(SnapToGrid(Record.PlannedBounds), Record.Members);
	if (Clusters.SplitEnclosed >= Clusters.WholeEnclosed) { return {}; }
	return Clusters;
}

bool FK2GraphFormatter::FFormatRun::IsSplittableRecord(const FCommentRecord& Record, const FSplitCandidates& Candidates) const
{
	return !Record.Members.ContainsByPredicate(
		[this, &Candidates](const UEdGraphNode* Member)
		{
			return Member->IsA<UEdGraphNode_Comment>() || !FinalNodePositions.Contains(Member)
				|| !Candidates.Indices.Contains(Member);
		}
	);
}

TArray<int32> FK2GraphFormatter::FFormatRun::MemberIndicesOf(const FCommentRecord& Record, const FSplitCandidates& Candidates)
{
	TArray<int32> Indices;
	for (const UEdGraphNode* Member : Record.Members)
	{
		Indices.Add(Candidates.Indices.FindChecked(Member));
	}
	return Indices;
}

FK2GraphFormatter::FFormatRun::FCommentClusters FK2GraphFormatter::FFormatRun::ClustersOfSlices(
	const TConstArrayView<TArray<int32>> Slices, const TConstArrayView<UEdGraphNode*> Nodes
) const
{
	const double Padding = static_cast<double>(Settings.K2CommentPadding);
	FCommentClusters Clusters;
	for (const TArray<int32>& Slice : Slices)
	{
		TArray<UEdGraphNode*>& Cluster = Clusters.Members.AddDefaulted_GetRef();
		for (const int32 Index : Slice)
		{
			Cluster.Add(Nodes[Index]);
		}
		Clusters.Bounds.Add(SnapToGrid(InflateBox(ContentOf(Cluster), Padding)));
		Clusters.SplitEnclosed += CountEnclosedNonMembers(Clusters.Bounds.Last(), Cluster);
	}
	return Clusters;
}

FBox2D FK2GraphFormatter::FFormatRun::ContentOf(const TConstArrayView<UEdGraphNode*> Members) const
{
	FBox2D Content(EForceInit::ForceInit);
	for (const UEdGraphNode* Member : Members)
	{
		Content += PlannedNodeBox(*Member);
	}
	return Content;
}

int32 FK2GraphFormatter::FFormatRun::CountEnclosedNonMembers(const FBox2D& Bounds, const TArray<UEdGraphNode*>& Members) const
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
		Count += StrictlyContains(Bounds, PlannedNodeBox(*Candidate)) ? 1 : 0;
	}
	return Count;
}

void FK2GraphFormatter::FFormatRun::ApplyCommentSplit(FCommentRecord& Record, FCommentClusters Clusters, FSplitCoverage& SplitCoverage)
{
	if (Style.bCommentSplitSkipsRerouteOnlyParts)
	{
		Clusters = DropRerouteOnlyClusters(Record, MoveTemp(Clusters), SplitCoverage);
	}
	SplitCoverage.FindOrAdd(Record.Comment, Record.PlannedBounds);
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Comment split: '%s' became %d comments, one per slice of its members (%d enclosed non-members -> %d)."),
			*Record.Comment->GetName(),
			Clusters.Members.Num(),
			Clusters.WholeEnclosed,
			Clusters.SplitEnclosed
		)
	);
	Record.Members = Clusters.Members[0];
	Record.PlannedBounds = Clusters.Bounds[0];
	AddCommentSplits(Record.Comment, Clusters);
}

FK2GraphFormatter::FFormatRun::FCommentClusters FK2GraphFormatter::FFormatRun::DropRerouteOnlyClusters(
	const FCommentRecord& Record, FCommentClusters Clusters, FSplitCoverage& SplitCoverage
)
{
	FCommentClusters Kept = WithoutRerouteOnlyClusters(Clusters);
	if (Kept.Members.IsEmpty() || Kept.Members.Num() >= Clusters.Members.Num()) { return Clusters; }
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Comment split: '%s' dropped %d slice(s) that held only reroutes."),
			*Record.Comment->GetName(),
			Clusters.Members.Num() - Kept.Members.Num()
		)
	);
	MembershipRewrites.Add(Record.Comment);
	FBox2D KeptContent(EForceInit::ForceInit);
	for (const TArray<UEdGraphNode*>& Cluster : Kept.Members)
	{
		KeptContent += ContentOf(Cluster);
	}
	SplitCoverage.Add(Record.Comment, InflateBox(KeptContent, static_cast<double>(Settings.K2CommentPadding)));
	return Kept;
}

FK2GraphFormatter::FFormatRun::FCommentClusters FK2GraphFormatter::FFormatRun::WithoutRerouteOnlyClusters(
	const FCommentClusters& Clusters
)
{
	FCommentClusters Kept;
	Kept.SplitEnclosed = Clusters.SplitEnclosed;
	Kept.WholeEnclosed = Clusters.WholeEnclosed;
	for (int32 Index = 0; Index < Clusters.Members.Num(); ++Index)
	{
		const bool bOnlyReroutes =
			Algo::AllOf(Clusters.Members[Index], [](const UEdGraphNode* Member) { return Member->IsA<UK2Node_Knot>(); });
		if (bOnlyReroutes) { continue; }
		Kept.Members.Add(Clusters.Members[Index]);
		Kept.Bounds.Add(Clusters.Bounds[Index]);
	}
	return Kept;
}

void FK2GraphFormatter::FFormatRun::AddCommentSplits(UEdGraphNode_Comment* Source, const FCommentClusters& Clusters)
{
	for (int32 Index = 1; Index < Clusters.Members.Num(); ++Index)
	{
		FCommentSplit& Split = CommentSplits.Emplace_GetRef();
		Split.Source = Source;
		Split.Members = Clusters.Members[Index];
		Split.Bounds = Clusters.Bounds[Index];
		Split.Name = MakeUniqueObjectName(&Graph, UEdGraphNode_Comment::StaticClass());
	}
}

void FK2GraphFormatter::FFormatRun::RefitCommentsAroundSplits(const FSplitCoverage& SplitCoverage)
{
	TSet<const UEdGraphNode*> Resized;
	for (const UEdGraphNode_Comment* Comment : MembershipRewrites)
	{
		Resized.Add(Comment);
	}
	for (const int32 CommentIndex : CommentApplicationOrder)
	{
		if (Resized.IsEmpty()) { break; }
		FCommentRecord& Record = CommentRecords[CommentIndex];
		if (!NeedsRefit(Record, Resized, SplitCoverage)) { continue; }
		const FBox2D Content = RefitContent(Record, SplitCoverage);
		if (!Content.bIsValid) { continue; }
		Record.PlannedBounds = InflateBox(Content, static_cast<double>(Settings.K2CommentPadding));
		Resized.Add(Record.Comment);
	}
}

bool FK2GraphFormatter::FFormatRun::NeedsRefit(
	const FCommentRecord& Record, const TSet<const UEdGraphNode*>& Resized, const FSplitCoverage& SplitCoverage
)
{
	return !SplitCoverage.Contains(Record.Comment) && !Record.KeptBlockShift.IsSet()
		&& Record.Members.ContainsByPredicate([&Resized](const UEdGraphNode* Member) { return Resized.Contains(Member); });
}

FBox2D FK2GraphFormatter::FFormatRun::RefitContent(const FCommentRecord& Record, const FSplitCoverage& SplitCoverage) const
{
	FBox2D Content(EForceInit::ForceInit);
	for (const UEdGraphNode* Member : Record.Members)
	{
		Content += MemberCoverage(*Member, SplitCoverage);
	}
	return Content;
}

FBox2D FK2GraphFormatter::FFormatRun::MemberCoverage(const UEdGraphNode& Member, const FSplitCoverage& SplitCoverage) const
{
	const UEdGraphNode_Comment* MemberComment = Cast<UEdGraphNode_Comment>(&Member);
	if (MemberComment == nullptr) { return PlannedNodeBox(Member); }
	if (const FBox2D* Coverage = SplitCoverage.Find(MemberComment)) { return *Coverage; }
	if (const int32* MemberIndex = CommentRecordIndices.Find(MemberComment))
	{
		return CommentRecords[*MemberIndex].PlannedBounds;
	}
	return PlannedNodeBox(Member);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectCommentChanges()
{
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
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::GrowCommentsAroundEnclosed()
{
	CommentPadding = static_cast<double>(Settings.K2CommentPadding);
	if (Style.bNestedCommentsGrowParents)
	{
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
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RepeatForAbsorbedMembers()
{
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
			FFormatRequest Next = MakeRequest();
			Next.AbsorbedMembers = &NextAbsorbed;
			Next.MembershipPass = MembershipPass + 1;
			Result = FormatInternal(Next);
			return EStep::Finished;
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportCommentGrowth()
{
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
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RecollectCommentChanges()
{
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
	return EStep::Continue;
}

namespace
{
[[nodiscard]]
TSet<const UEdGraphNode*> RecordedNodesOf(const FCommentRecord& Record)
{
	TSet<const UEdGraphNode*> Recorded;
	for (const UEdGraphNode* Member : Record.Members)
	{
		Recorded.Add(Member);
	}
	for (const UEdGraphNode* NonMember : Record.NonMembers)
	{
		Recorded.Add(NonMember);
	}
	return Recorded;
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportEnclosedNonMembers()
{
	for (const FCommentRecord& Record : CommentRecords)
	{
		ReportUnabsorbedNonMembers(*Record.Comment, Record.Comment->GetName(), Record.NonMembers);
		ReportPartialCommentOverlaps(Record);
	}
	for (const FCommentSplit& Split : CommentSplits)
	{
		ReportUnabsorbedNonMembers(*Split.Source, Split.Name.ToString(), Split.NonMembers);
	}
	if (!bFormatsWholeGraph) { ReportMembersLeavingUnselectedComments(); }
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::ReportMembersLeavingUnselectedComments()
{
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get());
		if (Comment != nullptr && !AffectedComments.Contains(Comment)) { ReportMembersLeaving(*Comment); }
	}
}

void FK2GraphFormatter::FFormatRun::ReportMembersLeaving(const UEdGraphNode_Comment& Comment)
{
	const FBox2D Bounds = ResolveCurrentNodeBounds(Comment, Geometry);
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Member = Pointer.Get();
		if (Member == nullptr || !Scope.Contains(Member) || !IsOriginalCommentMember(Graph, Geometry, Comment, *Member))
		{
			continue;
		}
		if (StrictlyContains(Bounds, FinalBounds(*Member))) { continue; }
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("C1: selected '%s' leaves unselected comment '%s'; the comment is not resized."),
				*Member->GetName(),
				*Comment.GetName()
			)
		);
	}
}

bool FK2GraphFormatter::FFormatRun::WasAbsorbedInto(const UEdGraphNode& Comment, const UEdGraphNode& Node) const
{
	const TSet<const UEdGraphNode*>* Absorbed = AbsorbedMembers.Find(&Comment);
	return Absorbed != nullptr && Absorbed->Contains(&Node);
}

void FK2GraphFormatter::FFormatRun::ReportUnabsorbedNonMembers(
	const UEdGraphNode& Comment, const FString& CommentName, const TArray<const UEdGraphNode*>& NonMembers
)
{
	for (const UEdGraphNode* NonMember : NonMembers)
	{
		if (WasAbsorbedInto(Comment, *NonMember)) { continue; }
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("C1: comment '%s' encloses non-member '%s'; a later format reads it as a member."),
				*CommentName,
				*NonMember->GetName()
			)
		);
	}
}

void FK2GraphFormatter::FFormatRun::ReportPartialCommentOverlaps(const FCommentRecord& Record)
{
	const TSet<const UEdGraphNode*> Recorded = RecordedNodesOf(Record);
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		const UEdGraphNode_Comment* Other = Cast<UEdGraphNode_Comment>(GraphNodePointer.Get());
		if (Other == nullptr || Other == Record.Comment || Recorded.Contains(Other)) { continue; }
		if (!IsUnreportedPartialOverlap(Record, *Other)) { continue; }
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("C1: comment '%s' partly overlaps comment '%s'."), *Record.Comment->GetName(), *Other->GetName()
			)
		);
	}
}

bool FK2GraphFormatter::FFormatRun::IsUnreportedPartialOverlap(const FCommentRecord& Record, const UEdGraphNode_Comment& Other) const
{
	const FBox2D OtherBounds = FinalBounds(Other);
	const bool bPlannedNested = StrictlyContains(OtherBounds, Record.PlannedBounds);
	const bool bReportedByOther = CommentRecordIndices.Contains(&Other) && Other.GetName() < Record.Comment->GetName();
	return Record.PlannedBounds.Intersect(OtherBounds) && !bPlannedNested && !bReportedByOther;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PrepareRouting()
{
	SafetySkippedRerouteWireCount = 0;
	bNodeLayoutAcceptedBeforeRouting = ReadabilityRegression.IsEmpty();
	if (RoutesWires()) { BuildRerouteInputs(); }
	return EStep::Continue;
}

namespace
{
enum class ELaneAdded : uint8
{
	No,
	Yes,
};

enum class ELaneNeed : uint8
{
	None,
	Needed,
};

enum class EReaderTap : uint8
{
	OwnLane,
	Tapped,
};

[[nodiscard]]
ELaneAdded EitherAdded(const ELaneAdded First, const ELaneAdded Second)
{ return First == ELaneAdded::Yes || Second == ELaneAdded::Yes ? ELaneAdded::Yes : ELaneAdded::No; }

struct FGeneratedLaneInputs
{
	TArray<FRerouteEdge>& Edges;
	TArray<FRerouteLane>& DocumentLanes;
	TArray<FString>& Diagnostics;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	const TMap<UEdGraphNode*, FVector2D>& PlannedSizes;
	const FGraphGeometrySnapshot& Geometry;
	TConstArrayView<FPlannedAdapterNode> PlannedNodes;
	const FGraphFormattingStyle& Style;
	const FRerouteSettings& LaneSettings;
	double LayoutCellSize = 0.0;
	double GridSize = 0.0;
	double LaneRowSpacing = 0.0;
};

class FGeneratedLanePlanner
{
public:
	explicit FGeneratedLanePlanner(const FGeneratedLaneInputs& InInputs);
	FGeneratedLanePlanner(const FGeneratedLanePlanner&) = delete;
	FGeneratedLanePlanner& operator=(const FGeneratedLanePlanner&) = delete;

	[[nodiscard]]
	TArray<FPlannedReroute> Plan();

private:
	using FSharedLaneKey = TPair<const UEdGraphPin*, bool>;

	struct FLaneKnot
	{
		FVector2D Centre = FVector2D::ZeroVector;
		TArray<int32> TapEdges;
	};

	struct FBundleMemberPlan
	{
		ELaneAdded Added = ELaneAdded::No;
		FString TraceText;
	};

	void CollectLaneObstacles();
	void SortLaneOrder();
	void ReserveExistingRoutes();
	void ReserveExistingRoute(const FRerouteEdge& Edge);
	void CollectUnderNodePins();
	void CollectLaneComponents();
	void GroupSharedLanes();
	void GroupLaneBundles();
	void CollectBundleMembers();
	void JoinMembersWithSameEnds(TArray<int32>& Roots) const;
	void BuildBundles(TArray<int32>& Roots);
	void IndexBundles();
	void RunLanePasses();
	[[nodiscard]]
	ELaneAdded RunLanePass(int32 LanePass, const TArray<int32>& PassOrder);
	[[nodiscard]]
	ELaneAdded PlanPassEdge(int32 LanePass, int32 Index);
	[[nodiscard]]
	ELaneAdded PlanEdgeBundle(int32 Bundle, int32 Index);
	[[nodiscard]]
	ELaneAdded PlanEdgeSharedLane(const FRerouteEdge& Edge);
	[[nodiscard]]
	ELaneAdded PlanOwnLane(int32 Index);
	void ReportCounts();

	[[nodiscard]]
	ELaneAdded PlanSharedLane(TArray<int32> Members, int32 TrunkChoice, TOptional<ELaneSide> UpChoice);
	void SortSharedMembers(TArray<int32>& Members) const;
	[[nodiscard]]
	FLaneRequest MakeTrunkRequest(const TArray<int32>& Members, TOptional<ELaneSide> UpChoice);
	void TapReaders(const TArray<int32>& Members, const TArray<FVector2D>& Trunk, TArray<FLaneKnot>& Knots);
	[[nodiscard]]
	EReaderTap TapReader(int32 Reader, int32 BranchKnots, TArray<FLaneKnot>& Knots) const;
	[[nodiscard]]
	TArray<int32> TapOrder(const TArray<FLaneKnot>& Knots, int32 Before, double InputX) const;
	void PruneUntappedKnots(const TArray<FVector2D>& Trunk, TArray<FLaneKnot>& Knots) const;
	void TraceSharedLane(const TArray<int32>& Members, const TArray<FVector2D>& Trunk, const TArray<FLaneKnot>& Knots);
	void CommitSharedLane(int32 TrunkIndex, const TArray<FLaneKnot>& Knots);

	[[nodiscard]]
	ELaneAdded PlanLaneBundle(int32 Bundle);
	[[nodiscard]]
	ELaneSide BundleSideOf(const TArray<int32>& Members) const;
	[[nodiscard]]
	FBundleMemberPlan PlanBundleMember(int32 Member, ELaneSide Side);
	[[nodiscard]]
	int32 BundleTrunk(const TArray<int32>& MemberEdges, ELaneSide Side) const;
	[[nodiscard]]
	ELaneAdded PlanBundleEdge(int32 Index, ELaneSide Side);
	[[nodiscard]]
	bool IsLaneOnBundleSide(const FRerouteEdge& Edge, ELaneSide Side) const;
	[[nodiscard]]
	FString LaneRowText(const FRerouteEdge& Edge) const;
	[[nodiscard]]
	double BundleSourceY(int32 Member) const;
	[[nodiscard]]
	bool IsBundleTraced(const TArray<int32>& Members) const;

	[[nodiscard]]
	bool IsLaneCandidate(const FRerouteEdge& Edge) const;
	[[nodiscard]]
	bool PassesUnderNode(const FRerouteEdge& Edge, TConstArrayView<FVector2D> Waypoints) const;
	[[nodiscard]]
	bool NeedsLane(const FRerouteEdge& Edge) const;
	[[nodiscard]]
	bool EntersBoxes(const FRerouteEdge& Edge, TConstArrayView<FVector2D> Waypoints, TConstArrayView<FBox2D> Boxes) const;
	[[nodiscard]]
	bool StraightWireCrowdsNode(const FRerouteEdge& Edge) const;
	[[nodiscard]]
	TArray<FBox2D> ForeignComponentBoxesOf(const FRerouteEdge& Edge) const;
	[[nodiscard]]
	bool ReaderAbovePin(const FRerouteEdge& Edge) const;
	[[nodiscard]]
	bool IsTraced(const FRerouteEdge& Edge) const;
	[[nodiscard]]
	FLaneRequest MakeLaneRequest(int32 Index);
	[[nodiscard]]
	TArray<FVector2D> PlanLane(const FLaneRequest& Request);
	void AddOtherWires(FLaneRequest& Request, int32 Index) const;
	void AddLaneRoute(FRerouteEdge& Edge, TArray<FVector2D> Waypoints, const FString& TapOfKey, int32 TapKnotIndex);
	[[nodiscard]]
	FSharedLaneKey SharedLaneKeyOf(const FRerouteEdge& Edge) const;
	void TracePassEdge(int32 LanePass, const FRerouteEdge& Edge, ELaneNeed Need);
	void TraceLaneResult(const TArray<FVector2D>& Centres);

	TArray<FRerouteEdge>& Edges;
	TArray<FRerouteLane>& DocumentLanes;
	TArray<FString>& Diagnostics;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	const TMap<UEdGraphNode*, FVector2D>& PlannedSizes;
	const FGraphGeometrySnapshot& Geometry;
	const TConstArrayView<FPlannedAdapterNode> PlannedNodes;
	const FGraphFormattingStyle& Style;
	const FRerouteSettings& LaneSettings;
	const double LayoutCellSize;
	const double GridSize;
	const double LaneRowSpacing;
	const bool bKnotRun;
	const bool bRetryFailedLanes;
	const ELaneOtherSide LanesNearerSide;
	const FString LaneTraceFilter;
	const bool bTriggerEveryWire;
	const bool bTriggerBesideSibling;
	const bool bCornerLanes;
	const bool bCornerGutters;
	const double LaneTriggerClearance;
	const int32 LaneMaxDropCells;
	const bool bEndLanesAtPreviousExit;
	const bool bLaneUpToUpperReaders;
	const EGraphLaneBundles LaneBundleMode;
	const EWireCheckShape WireCheckShape;
	FLanePlanOptions LaneOptions;

	TMap<UEdGraphNode*, FBox2D> LaneObstacles;
	TArray<int32> LaneOrder;
	TArray<FLaneClimb> DocumentClimbs;
	TSet<const UEdGraphPin*> PinsWithUnderNodeWire;
	TMap<const UEdGraphNode*, int32> LaneNodeComponents;
	TMap<int32, FBox2D> LaneComponentBoxes;
	TMap<FSharedLaneKey, TArray<int32>> SharedLaneGroups;
	TSet<FSharedLaneKey> PlannedSharedLanes;
	TArray<TArray<int32>> LaneBundleMembers;
	TArray<TArray<int32>> LaneBundles;
	TMap<int32, int32> LaneBundleOf;
	TSet<int32> PlannedLaneBundles;
	TArray<int32> FailedLaneRequests;
	TArray<FPlannedReroute> LaneRoutes;
	int32 SharedLaneCount = 0;
	int32 SharedLaneTapCount = 0;
	int32 SharedLaneOwnLaneCount = 0;
	int32 LaneBundleMemberCount = 0;
	int32 LaneBundleOffSideCount = 0;
};

[[nodiscard]]
FString ReadRouteTraceFilter()
{
	const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Debug.RouteTrace"));
	return Variable != nullptr ? Variable->GetString() : FString();
}

FGeneratedLanePlanner::FGeneratedLanePlanner(const FGeneratedLaneInputs& InInputs)
	: Edges(InInputs.Edges)
	, DocumentLanes(InInputs.DocumentLanes)
	, Diagnostics(InInputs.Diagnostics)
	, Positions(InInputs.Positions)
	, PlannedSizes(InInputs.PlannedSizes)
	, Geometry(InInputs.Geometry)
	, PlannedNodes(InInputs.PlannedNodes)
	, Style(InInputs.Style)
	, LaneSettings(InInputs.LaneSettings)
	, LayoutCellSize(InInputs.LayoutCellSize)
	, GridSize(InInputs.GridSize)
	, LaneRowSpacing(InInputs.LaneRowSpacing)
	, bKnotRun(CVarLaneReservesRerouteSpanOnly.GetValueOnAnyThread() != 0)
	, bRetryFailedLanes(CVarRetryLanesUntilStable.GetValueOnAnyThread() != 0)
	, LanesNearerSide(
		  static_cast<ELaneOtherSide>(ReadChoiceSwitch(CVarGeneratedLanesMayGoAbove, GeneratedLanesMayGoAboveChoices, 0))
	  )
	, LaneTraceFilter(ReadRouteTraceFilter())
	, bTriggerEveryWire(InInputs.Style.bStraightWireModel && InInputs.Style.bNearMissWireTakesLane)
	, bTriggerBesideSibling(
		  InInputs.Style.bStraightWireModel && !bTriggerEveryWire
		  && CVarNearMissLaneOnlyIfSiblingUnderNode.GetValueOnAnyThread() != 0
	  )
	, bCornerLanes(InInputs.Style.bStraightWireModel && InInputs.Style.bLaneEndsWithCornerReroute)
	, bCornerGutters(bCornerLanes && InInputs.Style.bCornerClimbInColumnGap)
	, LaneTriggerClearance(bTriggerEveryWire || bTriggerBesideSibling ? InInputs.LaneSettings.ObstacleClearance : 0.0)
	, LaneMaxDropCells(FMath::Max(0, InInputs.Style.LaneMaxDistanceCells))
	, bEndLanesAtPreviousExit(
		  InInputs.Style.bLaneReroutesAtBranches && InInputs.Style.bLaneBranchRerouteAtPreviousExit
		  && InInputs.Style.bLaneEndsAtPreviousColumn
	  )
	, bLaneUpToUpperReaders(InInputs.Style.bLaneClimbsToUpperReaders)
	, LaneBundleMode(InInputs.Style.LaneBundlesFromOneNode)
	, WireCheckShape(WireCheckShapeOf(InInputs.Style))
{
	LaneOptions.Cell = LayoutCellSize;
	LaneOptions.Microgrid = GridSize;
	LaneOptions.LaneEdges = Style.bColumnReroutes ? ELaneEdges::Column : ELaneEdges::Ordinary;
	LaneOptions.MaxKnots = LaneSettings.MaxKnotsPerWire;
	LaneOptions.UnclearLane = EUnclearLane::Reject;
	LaneOptions.OtherSide = LanesNearerSide;
	LaneOptions.WireCheckShape = WireCheckShape;
}

TArray<FPlannedReroute> FGeneratedLanePlanner::Plan()
{
	CollectLaneObstacles();
	SortLaneOrder();
	ReserveExistingRoutes();
	CollectUnderNodePins();
	CollectLaneComponents();
	GroupSharedLanes();
	GroupLaneBundles();
	RunLanePasses();
	ReportCounts();
	return MoveTemp(LaneRoutes);
}

void FGeneratedLanePlanner::CollectLaneObstacles()
{
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : Positions)
	{
		UEdGraphNode* Node = Planned.Key;
		if (Node == nullptr || Node->IsA<UK2Node_Knot>() || Node->IsA<UEdGraphNode_Comment>()) { continue; }
		const FVector2D* Size = PlannedSizes.Find(Node);
		LaneObstacles.Add(
			Node, Size != nullptr ? MakeNodeBox(Planned.Value, *Size) : ResolveCurrentNodeBounds(*Node, Geometry)
		);
	}
}

void FGeneratedLanePlanner::SortLaneOrder()
{
	for (int32 Index = 0; Index < Edges.Num(); ++Index)
	{
		LaneOrder.Add(Index);
	}
	LaneOrder.Sort(
		[this](const int32 A, const int32 B)
		{
			const FRerouteEdge& Left = Edges[A];
			const FRerouteEdge& Right = Edges[B];
			if (Left.bExecution != Right.bExecution) { return Left.bExecution; }
			return Left.StableKey < Right.StableKey;
		}
	);
}

void FGeneratedLanePlanner::ReserveExistingRoutes()
{
	for (const FRerouteEdge& Edge : Edges)
	{
		if (Edge.bExistingGeneratedRoute && !Edge.PreferredWaypoints.IsEmpty()) { ReserveExistingRoute(Edge); }
	}
}

void FGeneratedLanePlanner::ReserveExistingRoute(const FRerouteEdge& Edge)
{
	const TArray<FVector2D>& Waypoints = Edge.PreferredWaypoints;
	const double LaneY = Waypoints[0].Y;
	const bool bCorner = LaneEndsWithCorner(Waypoints) && FMath::IsNearlyEqual(Waypoints.Last().Y, Edge.InputAnchor.Y);
	const bool bOneRow = Algo::AllOf(
		TConstArrayView<FVector2D>(Waypoints).LeftChop(bCorner ? 1 : 0),
		[LaneY](const FVector2D& Waypoint) { return FMath::IsNearlyEqual(Waypoint.Y, LaneY); }
	);
	if (!bOneRow) { return; }
	if (bCorner)
	{
		const double CornerY = Waypoints.Last().Y;
		DocumentClimbs.Add(FLaneClimb{ Waypoints.Last().X, FMath::Min(CornerY, LaneY), FMath::Max(CornerY, LaneY) });
	}
	double Left = bKnotRun ? TNumericLimits<double>::Max() : FMath::Min(Edge.OutputAnchor.X, Edge.InputAnchor.X);
	double Right = bKnotRun ? TNumericLimits<double>::Lowest() : FMath::Max(Edge.OutputAnchor.X, Edge.InputAnchor.X);
	for (const FVector2D& Waypoint : Waypoints)
	{
		Left = FMath::Min(Left, Waypoint.X - RerouteKnotWidth * 0.5);
		Right = FMath::Max(Right, Waypoint.X + RerouteKnotWidth * 0.5);
	}
	TArray<FVector2D> Path;
	if (bKnotRun)
	{
		TArray<FVector2D> Logical{ Edge.OutputAnchor };
		Logical.Append(Waypoints);
		Logical.Add(Edge.InputAnchor);
		Path = FK2RerouteRouter::BuildCheckPolyline(Logical, WireCheckShape);
	}
	DocumentLanes.Add(FRerouteLane{ LaneY, Left, Right, MoveTemp(Path) });
}

void FGeneratedLanePlanner::CollectUnderNodePins()
{
	if (!bTriggerBesideSibling) { return; }
	for (const FRerouteEdge& Edge : Edges)
	{
		if (IsLaneCandidate(Edge) && PassesUnderNode(Edge, {})) { PinsWithUnderNodeWire.Add(Edge.OutputPin); }
	}
}

void FGeneratedLanePlanner::CollectLaneComponents()
{
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (PlannedNode.Node != nullptr && PlannedNode.ComponentIndex != INDEX_NONE)
		{
			LaneNodeComponents.Add(PlannedNode.Node, PlannedNode.ComponentIndex);
		}
	}
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : LaneObstacles)
	{
		if (const int32* Component = LaneNodeComponents.Find(Obstacle.Key))
		{
			LaneComponentBoxes.FindOrAdd(*Component, FBox2D(EForceInit::ForceInit)) += Obstacle.Value;
		}
	}
}

void FGeneratedLanePlanner::GroupSharedLanes()
{
	if (!Style.bWiresFromOnePinShareLane) { return; }
	for (const int32 Index : LaneOrder)
	{
		const FRerouteEdge& Edge = Edges[Index];
		if (Edge.bExecution || !IsLaneCandidate(Edge) || !NeedsLane(Edge)) { continue; }
		SharedLaneGroups.FindOrAdd(SharedLaneKeyOf(Edge)).Add(Index);
	}
}

void FGeneratedLanePlanner::GroupLaneBundles()
{
	if (LaneBundleMode == EGraphLaneBundles::Off) { return; }
	CollectBundleMembers();
	TArray<int32> Roots;
	for (int32 Member = 0; Member < LaneBundleMembers.Num(); ++Member)
	{
		Roots.Add(Member);
	}
	JoinMembersWithSameEnds(Roots);
	BuildBundles(Roots);
	IndexBundles();
}

void FGeneratedLanePlanner::CollectBundleMembers()
{
	TSet<FSharedLaneKey> GroupedKeys;
	for (const int32 Index : LaneOrder)
	{
		const FRerouteEdge& Edge = Edges[Index];
		if (Edge.bExecution || !IsLaneCandidate(Edge) || !NeedsLane(Edge)) { continue; }
		const FSharedLaneKey GroupKey = SharedLaneKeyOf(Edge);
		const TArray<int32>* Group = SharedLaneGroups.Find(GroupKey);
		if (Group == nullptr || Group->Num() < 2) { LaneBundleMembers.Add(TArray<int32>{ Index }); }
		else if (!GroupedKeys.Contains(GroupKey))
		{
			GroupedKeys.Add(GroupKey);
			LaneBundleMembers.Add(*Group);
		}
	}
}

[[nodiscard]]
int32 FindBundleRoot(TArray<int32>& Roots, int32 Member)
{
	while (Roots[Member] != Member)
	{
		Roots[Member] = Roots[Roots[Member]];
		Member = Roots[Member];
	}
	return Member;
}

void FGeneratedLanePlanner::JoinMembersWithSameEnds(TArray<int32>& Roots) const
{
	TMap<TPair<const UEdGraphNode*, const UEdGraphNode*>, int32> MemberByEnds;
	for (int32 Member = 0; Member < LaneBundleMembers.Num(); ++Member)
	{
		for (const int32 Index : LaneBundleMembers[Member])
		{
			const TPair<const UEdGraphNode*, const UEdGraphNode*> Ends(
				Edges[Index].OutputPin->GetOwningNodeUnchecked(), Edges[Index].InputPin->GetOwningNodeUnchecked()
			);
			if (const int32* Other = MemberByEnds.Find(Ends))
			{
				const int32 OtherRoot = FindBundleRoot(Roots, *Other);
				const int32 Root = FindBundleRoot(Roots, Member);
				Roots[FMath::Max(OtherRoot, Root)] = FMath::Min(OtherRoot, Root);
			}
			else
			{
				MemberByEnds.Add(Ends, Member);
			}
		}
	}
}

void FGeneratedLanePlanner::BuildBundles(TArray<int32>& Roots)
{
	TMap<int32, int32> BundleOfRoot;
	for (int32 Member = 0; Member < LaneBundleMembers.Num(); ++Member)
	{
		const int32 Root = FindBundleRoot(Roots, Member);
		if (const int32* Bundle = BundleOfRoot.Find(Root)) { LaneBundles[*Bundle].Add(Member); }
		else
		{
			BundleOfRoot.Add(Root, LaneBundles.Num());
			LaneBundles.Add(TArray<int32>{ Member });
		}
	}
	LaneBundles.RemoveAll([](const TArray<int32>& Bundle) { return Bundle.Num() < 2; });
}

void FGeneratedLanePlanner::IndexBundles()
{
	for (int32 Bundle = 0; Bundle < LaneBundles.Num(); ++Bundle)
	{
		LaneBundleMemberCount += LaneBundles[Bundle].Num();
		for (const int32 Member : LaneBundles[Bundle])
		{
			for (const int32 Index : LaneBundleMembers[Member])
			{
				LaneBundleOf.Add(Index, Bundle);
			}
		}
	}
}

void FGeneratedLanePlanner::RunLanePasses()
{
	for (int32 LanePass = 0; LanePass <= Edges.Num(); ++LanePass)
	{
		const TArray<int32> PassOrder = LanePass == 0 ? LaneOrder : FailedLaneRequests;
		FailedLaneRequests.Reset();
		const ELaneAdded Added = RunLanePass(LanePass, PassOrder);
		if (!bRetryFailedLanes || Added == ELaneAdded::No || FailedLaneRequests.IsEmpty()) { break; }
	}
}

ELaneAdded FGeneratedLanePlanner::RunLanePass(const int32 LanePass, const TArray<int32>& PassOrder)
{
	ELaneAdded Added = ELaneAdded::No;
	for (const int32 Index : PassOrder)
	{
		Added = EitherAdded(Added, PlanPassEdge(LanePass, Index));
	}
	return Added;
}

ELaneAdded FGeneratedLanePlanner::PlanPassEdge(const int32 LanePass, const int32 Index)
{
	FRerouteEdge& Edge = Edges[Index];
	if (!IsLaneCandidate(Edge)) { return ELaneAdded::No; }
	const ELaneNeed Need = NeedsLane(Edge) ? ELaneNeed::Needed : ELaneNeed::None;
	TracePassEdge(LanePass, Edge, Need);
	if (Need == ELaneNeed::None) { return ELaneAdded::No; }
	if (LanePass != 0 || Edge.bExecution) { return PlanOwnLane(Index); }
	if (const int32* Bundle = LaneBundleOf.Find(Index)) { return PlanEdgeBundle(*Bundle, Index); }
	const ELaneAdded Shared = PlanEdgeSharedLane(Edge);
	if (Edge.bExistingGeneratedRoute) { return Shared; }
	return EitherAdded(Shared, PlanOwnLane(Index));
}

ELaneAdded FGeneratedLanePlanner::PlanEdgeBundle(const int32 Bundle, const int32 Index)
{
	ELaneAdded Added = ELaneAdded::No;
	if (!PlannedLaneBundles.Contains(Bundle))
	{
		PlannedLaneBundles.Add(Bundle);
		Added = PlanLaneBundle(Bundle);
	}
	if (!Edges[Index].bExistingGeneratedRoute) { FailedLaneRequests.Add(Index); }
	return Added;
}

ELaneAdded FGeneratedLanePlanner::PlanEdgeSharedLane(const FRerouteEdge& Edge)
{
	const FSharedLaneKey GroupKey = SharedLaneKeyOf(Edge);
	const TArray<int32>* Group = SharedLaneGroups.Find(GroupKey);
	if (Group == nullptr || Group->Num() <= 1 || PlannedSharedLanes.Contains(GroupKey)) { return ELaneAdded::No; }
	PlannedSharedLanes.Add(GroupKey);
	return PlanSharedLane(*Group, INDEX_NONE, TOptional<ELaneSide>());
}

ELaneAdded FGeneratedLanePlanner::PlanOwnLane(const int32 Index)
{
	TArray<FVector2D> Centres = PlanLane(MakeLaneRequest(Index));
	if (IsTraced(Edges[Index])) { TraceLaneResult(Centres); }
	if (Centres.IsEmpty())
	{
		FailedLaneRequests.Add(Index);
		return ELaneAdded::No;
	}
	if (Style.bLaneReroutesAtBranches) { Centres = KeepLaneEnds(Centres); }
	AddLaneRoute(Edges[Index], MoveTemp(Centres), FString(), INDEX_NONE);
	return ELaneAdded::Yes;
}

void FGeneratedLanePlanner::ReportCounts()
{
	if (SharedLaneCount > 0)
	{
		Diagnostics.Add(
			FString::Printf(
				TEXT("Shared source lanes: %d lane(s), %d tap(s), %d reader(s) on their own lane."),
				SharedLaneCount,
				SharedLaneTapCount,
				SharedLaneOwnLaneCount
			)
		);
	}
	if (LaneBundleMode != EGraphLaneBundles::Off)
	{
		Diagnostics.Add(
			FString::Printf(
				TEXT("Lane bundles: %d bundle(s), %d member(s), %d member(s) off their bundle's side."),
				LaneBundles.Num(),
				LaneBundleMemberCount,
				LaneBundleOffSideCount
			)
		);
	}
}

ELaneAdded FGeneratedLanePlanner::PlanSharedLane(TArray<int32> Members, const int32 TrunkChoice, const TOptional<ELaneSide> UpChoice)
{
	SortSharedMembers(Members);
	if (TrunkChoice != INDEX_NONE && Members.Remove(TrunkChoice) > 0) { Members.Insert(TrunkChoice, 0); }
	const TArray<FVector2D> Trunk = PlanLane(MakeTrunkRequest(Members, UpChoice));
	if (Trunk.IsEmpty()) { return ELaneAdded::No; }
	TArray<FLaneKnot> Knots;
	for (const FVector2D& Centre : Trunk)
	{
		Knots.Add(FLaneKnot{ Centre });
	}
	TapReaders(Members, Trunk, Knots);
	if (Style.bLaneReroutesAtBranches) { PruneUntappedKnots(Trunk, Knots); }
	TraceSharedLane(Members, Trunk, Knots);
	CommitSharedLane(Members[0], Knots);
	return ELaneAdded::Yes;
}

void FGeneratedLanePlanner::SortSharedMembers(TArray<int32>& Members) const
{
	const int32* SourceComponent = LaneNodeComponents.Find(Edges[Members[0]].OutputPin->GetOwningNodeUnchecked());
	const auto InSourceGroup = [this, SourceComponent](const int32 Member)
	{
		const int32* Component = LaneNodeComponents.Find(Edges[Member].InputPin->GetOwningNodeUnchecked());
		return SourceComponent != nullptr && Component != nullptr && *Component == *SourceComponent;
	};
	Members.Sort(
		[this, &InSourceGroup](const int32 A, const int32 B)
		{
			if (InSourceGroup(A) != InSourceGroup(B)) { return InSourceGroup(A); }
			const FRerouteEdge& Left = Edges[A];
			const FRerouteEdge& Right = Edges[B];
			if (!FMath::IsNearlyEqual(Left.InputAnchor.X, Right.InputAnchor.X))
			{
				return Left.InputAnchor.X > Right.InputAnchor.X;
			}
			return Left.StableKey < Right.StableKey;
		}
	);
}

FLaneRequest FGeneratedLanePlanner::MakeTrunkRequest(const TArray<int32>& Members, const TOptional<ELaneSide> UpChoice)
{
	FLaneRequest TrunkRequest = MakeLaneRequest(Members[0]);
	TrunkRequest.bUpFromSource =
		bLaneUpToUpperReaders
		&& !Members.ContainsByPredicate([this](const int32 Member) { return !ReaderAbovePin(Edges[Member]); });
	if (UpChoice.IsSet()) { TrunkRequest.bUpFromSource = UpChoice.GetValue() == ELaneSide::Above; }
	return TrunkRequest;
}

void FGeneratedLanePlanner::TapReaders(const TArray<int32>& Members, const TArray<FVector2D>& Trunk, TArray<FLaneKnot>& Knots)
{
	const int32 BranchKnots = Knots.Num() - (LaneEndsWithCorner(Trunk) ? 1 : 0) - (bEndLanesAtPreviousExit ? 0 : 1);
	for (int32 Member = 1; Member < Members.Num(); ++Member)
	{
		SharedLaneOwnLaneCount += TapReader(Members[Member], BranchKnots, Knots) == EReaderTap::Tapped ? 0 : 1;
	}
}

EReaderTap FGeneratedLanePlanner::TapReader(const int32 Reader, const int32 BranchKnots, TArray<FLaneKnot>& Knots) const
{
	const FRerouteEdge& ReaderEdge = Edges[Reader];
	const double InputX = ReaderEdge.InputAnchor.X;
	const TArray<FBox2D> ReaderForeignBoxes = ForeignComponentBoxesOf(ReaderEdge);
	int32 Before = INDEX_NONE;
	for (int32 Knot = 0; Knot < BranchKnots; ++Knot)
	{
		if (Knots[Knot].Centre.X < InputX) { Before = Knot; }
	}
	if (Before == INDEX_NONE) { return EReaderTap::OwnLane; }
	for (const int32 Knot : TapOrder(Knots, Before, InputX))
	{
		TArray<FVector2D> Branch;
		for (int32 Prefix = 0; Prefix <= Knot; ++Prefix)
		{
			Branch.Add(Knots[Prefix].Centre);
		}
		if (PassesUnderNode(ReaderEdge, Branch) || EntersBoxes(ReaderEdge, Branch, ReaderForeignBoxes)) { continue; }
		Knots[Knot].TapEdges.Add(Reader);
		return EReaderTap::Tapped;
	}
	return EReaderTap::OwnLane;
}

TArray<int32> FGeneratedLanePlanner::TapOrder(const TArray<FLaneKnot>& Knots, const int32 Before, const double InputX) const
{
	const double EntryReach = RerouteKnotWidth + GridSize;
	const bool bEntry = InputX - Knots[Before].Centre.X <= EntryReach;
	const int32 Entry = bEntry ? Before : INDEX_NONE;
	const int32 Exit = bEntry ? Before - 1 : Before;
	const bool bExitFirst = Style.bLaneBranchRerouteAtPreviousExit;
	TArray<int32> Order;
	for (const int32 Knot : { bExitFirst ? Exit : Entry, bExitFirst ? Entry : Exit })
	{
		if (Knot >= 0) { Order.AddUnique(Knot); }
	}
	for (int32 Knot = FMath::Min(Before, Exit < 0 ? Before : Exit) - 1; Knot >= 0; --Knot)
	{
		Order.AddUnique(Knot);
	}
	return Order;
}

void FGeneratedLanePlanner::PruneUntappedKnots(const TArray<FVector2D>& Trunk, TArray<FLaneKnot>& Knots) const
{
	for (int32 Knot = Knots.Num() - (LaneEndsWithCorner(Trunk) ? 3 : 2); Knot > 0; --Knot)
	{
		if (Knots[Knot].TapEdges.IsEmpty()) { Knots.RemoveAt(Knot); }
	}
}

void FGeneratedLanePlanner::TraceSharedLane(
	const TArray<int32>& Members, const TArray<FVector2D>& Trunk, const TArray<FLaneKnot>& Knots
)
{
	const bool bTraced = Members.ContainsByPredicate([this](const int32 Member) { return IsTraced(Edges[Member]); });
	if (!bTraced) { return; }
	FString Text;
	for (const FLaneKnot& Knot : Knots)
	{
		Text += FString::Printf(TEXT(" %.0f"), Knot.Centre.X);
		for (const int32 TapEdge : Knot.TapEdges)
		{
			Text += FString::Printf(TEXT("[tap %.0f]"), Edges[TapEdge].InputAnchor.X);
		}
	}
	Diagnostics.Add(FString::Printf(TEXT("Trace shared lane: row %.0f knots%s"), Trunk[0].Y, *Text));
}

void FGeneratedLanePlanner::CommitSharedLane(const int32 TrunkIndex, const TArray<FLaneKnot>& Knots)
{
	const auto Prefix = [&Knots](const int32 Count)
	{
		TArray<FVector2D> Centres;
		for (int32 Knot = 0; Knot < Count; ++Knot)
		{
			Centres.Add(Knots[Knot].Centre);
		}
		return Centres;
	};
	FRerouteEdge& TrunkEdge = Edges[TrunkIndex];
	const FString TrunkKey = TrunkEdge.StableKey;
	AddLaneRoute(TrunkEdge, Prefix(Knots.Num()), FString(), INDEX_NONE);
	++SharedLaneCount;
	for (int32 Knot = 0; Knot < Knots.Num(); ++Knot)
	{
		for (const int32 TapEdge : Knots[Knot].TapEdges)
		{
			AddLaneRoute(Edges[TapEdge], Prefix(Knot + 1), TrunkKey, Knot);
			++SharedLaneTapCount;
		}
	}
}

ELaneAdded FGeneratedLanePlanner::PlanLaneBundle(const int32 Bundle)
{
	TArray<int32> Members = LaneBundles[Bundle];
	const ELaneSide Side = BundleSideOf(Members);
	Members.StableSort(
		[this, Side](const int32 A, const int32 B)
		{ return Side == ELaneSide::Above ? BundleSourceY(A) > BundleSourceY(B) : BundleSourceY(A) < BundleSourceY(B); }
	);
	FString Text;
	ELaneAdded Added = ELaneAdded::No;
	for (const int32 Member : Members)
	{
		FBundleMemberPlan MemberPlan = PlanBundleMember(Member, Side);
		Added = EitherAdded(Added, MemberPlan.Added);
		Text += MemberPlan.TraceText;
	}
	if (IsBundleTraced(Members))
	{
		Diagnostics.Add(
			FString::Printf(
				TEXT("Trace lane bundle: %s, %d member(s):%s"),
				Side == ELaneSide::Above ? TEXT("up") : TEXT("below"),
				Members.Num(),
				*Text
			)
		);
	}
	return Added;
}

ELaneSide FGeneratedLanePlanner::BundleSideOf(const TArray<int32>& Members) const
{
	const auto HasUpperReader = [this](const int32 Member)
	{
		return LaneBundleMembers[Member].ContainsByPredicate([this](const int32 Index)
															 { return ReaderAbovePin(Edges[Index]); });
	};
	const bool bUp = LaneBundleMode == EGraphLaneBundles::Together && bLaneUpToUpperReaders
				  && Algo::AllOf(Members, HasUpperReader);
	return bUp ? ELaneSide::Above : ELaneSide::Below;
}

FGeneratedLanePlanner::FBundleMemberPlan FGeneratedLanePlanner::PlanBundleMember(const int32 Member, const ELaneSide Side)
{
	const TArray<int32>& MemberEdges = LaneBundleMembers[Member];
	const int32 Trunk = BundleTrunk(MemberEdges, Side);
	FBundleMemberPlan MemberPlan;
	if (MemberEdges.Num() > 1)
	{
		PlannedSharedLanes.Add(SharedLaneKeyOf(Edges[MemberEdges[0]]));
		MemberPlan.Added = PlanSharedLane(MemberEdges, Trunk, TOptional<ELaneSide>(Side));
	}
	bool bOnSide = true;
	FString RowText;
	for (const int32 Index : MemberEdges)
	{
		MemberPlan.Added = EitherAdded(MemberPlan.Added, PlanBundleEdge(Index, Side));
		bOnSide = bOnSide && IsLaneOnBundleSide(Edges[Index], Side);
		RowText += LaneRowText(Edges[Index]);
	}
	LaneBundleOffSideCount += bOnSide ? 0 : 1;
	MemberPlan.TraceText = FString::Printf(
		TEXT(" [%s y %.0f rows%s%s]"),
		*Edges[MemberEdges[0]].OutputPin->PinName.ToString(),
		BundleSourceY(Member),
		*RowText,
		bOnSide ? TEXT("") : TEXT(" off side")
	);
	return MemberPlan;
}

int32 FGeneratedLanePlanner::BundleTrunk(const TArray<int32>& MemberEdges, const ELaneSide Side) const
{
	int32 Trunk = INDEX_NONE;
	for (const int32 Index : MemberEdges)
	{
		if (Side != ELaneSide::Above || !ReaderAbovePin(Edges[Index])) { continue; }
		const FRerouteEdge& Edge = Edges[Index];
		const bool bFarther = Trunk == INDEX_NONE
						   || (!FMath::IsNearlyEqual(Edge.InputAnchor.X, Edges[Trunk].InputAnchor.X)
								   ? Edge.InputAnchor.X > Edges[Trunk].InputAnchor.X
								   : Edge.StableKey < Edges[Trunk].StableKey);
		if (bFarther) { Trunk = Index; }
	}
	return Trunk;
}

ELaneAdded FGeneratedLanePlanner::PlanBundleEdge(const int32 Index, const ELaneSide Side)
{
	FRerouteEdge& Edge = Edges[Index];
	if (Edge.bExistingGeneratedRoute) { return ELaneAdded::No; }
	FLaneRequest Request = MakeLaneRequest(Index);
	Request.bUpFromSource = Side == ELaneSide::Above && ReaderAbovePin(Edge);
	TArray<FVector2D> Centres = PlanLane(Request);
	if (Centres.IsEmpty()) { return ELaneAdded::No; }
	if (Style.bLaneReroutesAtBranches) { Centres = KeepLaneEnds(Centres); }
	AddLaneRoute(Edge, MoveTemp(Centres), FString(), INDEX_NONE);
	return ELaneAdded::Yes;
}

bool FGeneratedLanePlanner::IsLaneOnBundleSide(const FRerouteEdge& Edge, const ELaneSide Side) const
{
	if (!Edge.bExistingGeneratedRoute || Edge.PreferredWaypoints.IsEmpty()) { return false; }
	const double Row = Edge.PreferredWaypoints[0].Y;
	return Side == ELaneSide::Above ? Row <= Edge.OutputAnchor.Y + ReadabilityEpsilon
									: Row >= Edge.OutputAnchor.Y - ReadabilityEpsilon;
}

FString FGeneratedLanePlanner::LaneRowText(const FRerouteEdge& Edge) const
{
	if (!Edge.bExistingGeneratedRoute || Edge.PreferredWaypoints.IsEmpty()) { return FString(TEXT(" none")); }
	return FString::Printf(TEXT(" %.0f"), Edge.PreferredWaypoints[0].Y);
}

double FGeneratedLanePlanner::BundleSourceY(const int32 Member) const
{ return Edges[LaneBundleMembers[Member][0]].OutputAnchor.Y; }

bool FGeneratedLanePlanner::IsBundleTraced(const TArray<int32>& Members) const
{
	return Members.ContainsByPredicate(
		[this](const int32 Member)
		{
			return LaneBundleMembers[Member].ContainsByPredicate([this](const int32 Index)
																 { return IsTraced(Edges[Index]); });
		}
	);
}

bool FGeneratedLanePlanner::IsLaneCandidate(const FRerouteEdge& Edge) const
{
	if (Edge.bReservationOnly || Edge.bExistingGeneratedRoute || Edge.OutputPin == nullptr || Edge.InputPin == nullptr)
	{
		return false;
	}
	if (Edge.OutputPin->IsSnapped() || Edge.InputPin->IsSnapped()) { return false; }
	if (!Edge.bExecution && !LaneSettings.bRouteDataWires) { return false; }
	if (Edge.InputPin->LinkedTo.Num() != 1 && !(Edge.bExecution && LaneSettings.bAllowMergeInputs)) { return false; }
	return !Edge.OutputPin->GetOwningNodeUnchecked()->IsA<UK2Node_Knot>()
		&& !Edge.InputPin->GetOwningNodeUnchecked()->IsA<UK2Node_Knot>()
		&& Edge.InputAnchor.X >= Edge.OutputAnchor.X + 2.0 * LayoutCellSize;
}

bool FGeneratedLanePlanner::PassesUnderNode(const FRerouteEdge& Edge, const TConstArrayView<FVector2D> Waypoints) const
{
	TArray<FVector2D> Logical{ Edge.OutputAnchor };
	Logical.Append(Waypoints.GetData(), Waypoints.Num());
	Logical.Add(Edge.InputAnchor);
	const TArray<FVector2D> Drawn = FK2RerouteRouter::BuildCheckPolyline(Logical, WireCheckShape);
	const UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : LaneObstacles)
	{
		if (Obstacle.Key == OutputNode || Obstacle.Key == InputNode) { continue; }
		if (SegmentsContactWithBoxInterior(Drawn, Obstacle.Value) == EPolylineBoxContact::EntersInterior)
		{
			return true;
		}
	}
	return false;
}

bool FGeneratedLanePlanner::NeedsLane(const FRerouteEdge& Edge) const
{
	if (PassesUnderNode(Edge, {})) { return true; }
	if (LaneTriggerClearance <= 0.0) { return false; }
	if (!bTriggerEveryWire && !PinsWithUnderNodeWire.Contains(Edge.OutputPin)) { return false; }
	return StraightWireCrowdsNode(Edge);
}

bool FGeneratedLanePlanner::EntersBoxes(
	const FRerouteEdge& Edge, const TConstArrayView<FVector2D> Waypoints, const TConstArrayView<FBox2D> Boxes
) const
{
	if (Boxes.IsEmpty()) { return false; }
	TArray<FVector2D> Logical{ Edge.OutputAnchor };
	Logical.Append(Waypoints.GetData(), Waypoints.Num());
	Logical.Add(Edge.InputAnchor);
	return SliceBoxesContact(Logical, Boxes, WireCheckShape) == EPolylineBoxContact::EntersInterior;
}

bool FGeneratedLanePlanner::StraightWireCrowdsNode(const FRerouteEdge& Edge) const
{
	const UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : LaneObstacles)
	{
		if (Obstacle.Key == OutputNode || Obstacle.Key == InputNode) { continue; }
		if (SegmentIntersectsBoxInterior(Edge.OutputAnchor, Edge.InputAnchor, Obstacle.Value.ExpandBy(LaneTriggerClearance)))
		{
			return true;
		}
	}
	return false;
}

TArray<FBox2D> FGeneratedLanePlanner::ForeignComponentBoxesOf(const FRerouteEdge& Edge) const
{
	TArray<FBox2D> Boxes;
	const int32* SourceComponent = LaneNodeComponents.Find(Edge.OutputPin->GetOwningNodeUnchecked());
	const int32* TargetComponent = LaneNodeComponents.Find(Edge.InputPin->GetOwningNodeUnchecked());
	if (SourceComponent == nullptr || TargetComponent == nullptr || *SourceComponent != *TargetComponent)
	{
		return Boxes;
	}
	for (const TPair<int32, FBox2D>& Component : LaneComponentBoxes)
	{
		if (Component.Key == *SourceComponent || Component.Value.IsInside(Edge.OutputAnchor)
			|| Component.Value.IsInside(Edge.InputAnchor))
		{
			continue;
		}
		Boxes.Add(Component.Value);
	}
	return Boxes;
}

bool FGeneratedLanePlanner::ReaderAbovePin(const FRerouteEdge& Edge) const
{
	const FBox2D* Reader = LaneObstacles.Find(Edge.InputPin->GetOwningNodeUnchecked());
	return Reader != nullptr && Reader->Max.Y < Edge.OutputAnchor.Y;
}

bool FGeneratedLanePlanner::IsTraced(const FRerouteEdge& Edge) const
{ return !LaneTraceFilter.IsEmpty() && Edge.StableKey.Contains(LaneTraceFilter); }

FLaneRequest FGeneratedLanePlanner::MakeLaneRequest(const int32 Index)
{
	const FRerouteEdge& Edge = Edges[Index];
	FLaneRequest Request;
	if (IsTraced(Edge))
	{
		Request.Trace = ELaneTrace::On;
		Diagnostics.Add(FString::Printf(TEXT("Trace lane request: %s"), *Edge.StableKey));
	}
	Request.NodeComponents = &LaneNodeComponents;
	Request.MaxDropCells = LaneMaxDropCells;
	Request.RowPitch = LaneRowSpacing;
	Request.bCornerAtReader = bCornerLanes;
	Request.bCornerInGutters = bCornerGutters;
	Request.Climbs = DocumentClimbs;
	Request.bEndAtPreviousExit = bEndLanesAtPreviousExit;
	Request.bClearUnderReroutesOnly = Style.bLaneClearsOnlyNearReroutes;
	Request.bUpFromSource = bLaneUpToUpperReaders && ReaderAbovePin(Edge);
	Request.Key = Edge.StableKey;
	Request.Source = Edge.OutputAnchor;
	Request.Target = Edge.InputAnchor;
	Request.SourceNode = Edge.OutputPin->GetOwningNodeUnchecked();
	Request.TargetNode = Edge.InputPin->GetOwningNodeUnchecked();
	Request.SourcePin = Edge.OutputPin;
	Request.TargetPin = Edge.InputPin;
	Request.bAbove = Edge.InputPin->PinName == UEdGraphSchema_K2::PN_Self;
	Request.ForeignComponentBoxes = ForeignComponentBoxesOf(Edge);
	if (Style.ReserveRowsForDataWires == EGraphReservedRows::On && !Edge.bExecution)
	{
		Request.PreferredRow = Edge.PreferredLaneY;
	}
	if (LanesNearerSide == ELaneOtherSide::FewerCrossings) { AddOtherWires(Request, Index); }
	return Request;
}

TArray<FVector2D> FGeneratedLanePlanner::PlanLane(const FLaneRequest& Request)
{
	FLanePlan Lane = PlanRerouteLane(Request, LaneObstacles, DocumentLanes, LaneOptions);
	Diagnostics.Append(MoveTemp(Lane.Trace));
	if (Lane.Climb.IsSet()) { DocumentClimbs.Add(Lane.Climb.GetValue()); }
	return MoveTemp(Lane.Centres);
}

void FGeneratedLanePlanner::AddOtherWires(FLaneRequest& Request, const int32 Index) const
{
	for (int32 OtherIndex = 0; OtherIndex < Edges.Num(); ++OtherIndex)
	{
		const FRerouteEdge& Other = Edges[OtherIndex];
		if (OtherIndex == Index || Other.OutputPin == nullptr || Other.InputPin == nullptr) { continue; }
		TArray<FVector2D> Logical{ Other.OutputAnchor };
		if (Other.bExistingGeneratedRoute) { Logical.Append(Other.PreferredWaypoints); }
		Logical.Add(Other.InputAnchor);
		TArray<FVector2D> Drawn = FK2RerouteRouter::BuildCheckPolyline(Logical, WireCheckShape);
		const FBox2D Bounds = PolylineBounds(Drawn);
		Request.OtherWires.Emplace(Bounds, MoveTemp(Drawn));
	}
}

void FGeneratedLanePlanner::AddLaneRoute(
	FRerouteEdge& Edge, TArray<FVector2D> Waypoints, const FString& TapOfKey, const int32 TapKnotIndex
)
{
	FPlannedReroute& Planned = LaneRoutes.AddDefaulted_GetRef();
	Planned.Edge = Edge;
	Planned.Waypoints = Waypoints;
	Planned.OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	Planned.InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	Planned.OutputPinId = Edge.OutputPin->PinId;
	Planned.InputPinId = Edge.InputPin->PinId;
	Planned.TapOfKey = TapOfKey;
	Planned.TapKnotIndex = TapKnotIndex;
	Edge.bExistingGeneratedRoute = true;
	Edge.PreferredWaypoints = MoveTemp(Waypoints);
}

FGeneratedLanePlanner::FSharedLaneKey FGeneratedLanePlanner::SharedLaneKeyOf(const FRerouteEdge& Edge) const
{
	return FSharedLaneKey(Edge.OutputPin, !Style.bSharedLaneSingleSide && Edge.InputPin->PinName == UEdGraphSchema_K2::PN_Self);
}

void FGeneratedLanePlanner::TracePassEdge(const int32 LanePass, const FRerouteEdge& Edge, const ELaneNeed Need)
{
	if (!IsTraced(Edge)) { return; }
	Diagnostics.Add(
		FString::Printf(
			TEXT("Trace lane pass %d: out (%.0f,%.0f) in (%.0f,%.0f) under-node %d, lanes taken %d"),
			LanePass,
			Edge.OutputAnchor.X,
			Edge.OutputAnchor.Y,
			Edge.InputAnchor.X,
			Edge.InputAnchor.Y,
			Need == ELaneNeed::Needed ? 1 : 0,
			DocumentLanes.Num()
		)
	);
	for (const FRerouteLane& Lane : DocumentLanes)
	{
		Diagnostics.Add(FString::Printf(TEXT("Trace lane taken: y %.0f x %.0f..%.0f"), Lane.Y, Lane.Left, Lane.Right));
	}
}

void FGeneratedLanePlanner::TraceLaneResult(const TArray<FVector2D>& Centres)
{
	FString Text;
	for (const FVector2D& Centre : Centres)
	{
		Text += FString::Printf(TEXT("(%.0f,%.0f)"), Centre.X, Centre.Y);
	}
	Diagnostics.Add(FString::Printf(TEXT("Trace lane result: %s"), Text.IsEmpty() ? TEXT("none") : *Text));
}
} // namespace

TArray<FPlannedReroute> FK2GraphFormatter::FFormatRun::PlanGeneratedLanes(const FRerouteSettings& LaneSettings)
{
	if (bPreserveHumanLayout) { return {}; }
	const FGeneratedLaneInputs Inputs{
		RerouteEdges,     DocumentLanes,  Result.Diagnostics, CandidateReadabilityPositions,
		PlannedNodeSizes, Geometry,       PlannedNodes,       Style,
		LaneSettings,     LayoutCellSize, GridSize,           LaneRowSpacing,
	};
	return FGeneratedLanePlanner(Inputs).Plan();
}

void FK2GraphFormatter::FFormatRun::AttachPlannedRoutesToReadabilityEdges()
{
	for (const FPlannedReroute& PlannedRoute : ReroutePlan.Routes)
	{
		FAdapterEdgeRecord* ReadabilityEdge =
			ReadabilityEdgeRecords.FindByPredicate([&PlannedRoute](const FAdapterEdgeRecord& Edge)
												   { return Edge.Key == PlannedRoute.Edge.StableKey; });
		if (ReadabilityEdge == nullptr) { continue; }
		ReadabilityEdge->PlannedRouteWaypoints = PlannedRoute.Waypoints;
		ReadabilityEdge->TapOfKey = PlannedRoute.TapOfKey;
	}
}

void FK2GraphFormatter::FFormatRun::MeasureRoutedCandidate()
{
	CandidateEvaluation =
		EvaluateReadabilityCandidate((*ReadabilityContext), CandidateReadabilityPositions, EWirePaths::Planned);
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
	CandidatePhysicalWireNodes = MeasurePhysicalWires(CandidateReadabilityPositions, &PhysicalRouteOverrides);
	const FString PhysicalRegression =
		FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, CandidatePhysicalWireNodes);
	if (!PhysicalRegression.IsEmpty()) { ReadabilityRegression = PhysicalRegression; }
}

void FK2GraphFormatter::FFormatRun::ReportRoutedRegressionWithoutRejecting()
{
	if (bPreserveHumanLayout || ReadabilityRegression.IsEmpty()) { return; }
	Result.Diagnostics.Add(
		FString::Printf(TEXT("Report: compared with the authored graph, the routed layout %s."), *ReadabilityRegression)
	);
	ReadabilityRegression.Reset();
}

void FK2GraphFormatter::FFormatRun::ReportSkippedRouting()
{
	Result.Diagnostics.Append(ReroutePlan.Diagnostics);
	Result.Diagnostics.Add(FString::Printf(TEXT("Skipped routed layout because %s."), *ReadabilityRegression));
	const FString NewCrossingPair =
		FindFirstNewKey(CandidateReadability.ExecutionWireCrossings, OriginalReadability.ExecutionWireCrossings);
	if (NewCrossingPair.IsEmpty()) { return; }
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("First new routed execution-wire crossing: %s."),
			*DescribeCrossingPair(NewCrossingPair, ReadabilityEdgeRecords)
		)
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RejectUnsafeRouting(
	const FReadabilityMetrics& PreRoutingReadability, const FPhysicalWireNodeMetrics& PreRoutingPhysicalWireNodes
)
{
	ReportRoutedRegressionWithoutRejecting();
	if (ReadabilityRegression.IsEmpty()) { return EStep::Continue; }
	ReportSkippedRouting();
	if (bNodeLayoutAcceptedBeforeRouting && (!NodeChanges.IsEmpty() || !CommentChanges.IsEmpty()))
	{
		SafetySkippedRerouteWireCount = ReroutePlan.Routes.Num() + ReroutePlan.SkippedWires;
		ReroutePlan = FReroutePlan();
		CandidateReadability = PreRoutingReadability;
		CandidatePhysicalWireNodes = PreRoutingPhysicalWireNodes;
		ReadabilityRegression.Reset();
		Result.Diagnostics.Add(TEXT("Kept the accepted node layout and discarded only the unsafe reroute plan."));
		return EStep::Continue;
	}
	Result.Status = EK2FormatStatus::NoChanges;
	Result.bSafetyRejected = true;
	Result.Message = TEXT("No safe node-layout or reroute improvement was available; the authored graph was unchanged.");
	if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
	return EStep::Finished;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlanRoutedLayout()
{
	if (!RoutesWires()) { return EStep::Continue; }
	const FReadabilityMetrics PreRoutingReadability = CandidateReadability;
	const FPhysicalWireNodeMetrics PreRoutingPhysicalWireNodes = CandidatePhysicalWireNodes;
	const FRerouteSettings LaneSettings = MakeRerouteSettings();
	TArray<FPlannedReroute> LaneRoutes = PlanGeneratedLanes(LaneSettings);
	ReroutePlan = FK2RerouteRouter::Plan(RerouteEdges, RerouteObstacles, Scope, LaneSettings, GridSize);
	ReroutePlan.Routes.Append(MoveTemp(LaneRoutes));
	AttachPlannedRoutesToReadabilityEdges();
	MeasureRoutedCandidate();
	return RejectUnsafeRouting(PreRoutingReadability, PreRoutingPhysicalWireNodes);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::StopWhenUnchanged()
{
	if (NodeChanges.IsEmpty() && CommentChanges.IsEmpty() && !RoutesWires())
	{
		Result.Status = EK2FormatStatus::NoChanges;
		Result.Message = TEXT("The graph is already formatted.");
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ScoreResult()
{
	Result.AuthoredReadabilityPenalty =
		ComputeReadabilityPenalty(MakeReadabilityScoreTerms(OriginalReadability), LayoutCellSize);
	Result.PlannedReadabilityPenalty =
		ComputeReadabilityPenalty(MakeReadabilityScoreTerms(CandidateReadability), LayoutCellSize);
	Result.FormattedReadabilityPenalty = Result.PlannedReadabilityPenalty;
	Result.PlannedRerouteWireCount = RoutesWires() ? ReroutePlan.Routes.Num() : 0;
	Result.StartWiresUnderNodes = OriginalPhysicalWireNodes.WiresThroughNodes.Num();
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Score: readability penalty authored %.2f, formatted %.2f; drawn wires under nodes %d, %d."),
			Result.AuthoredReadabilityPenalty.GetValue(),
			Result.FormattedReadabilityPenalty.GetValue(),
			OriginalPhysicalWireNodes.WiresThroughNodes.Num(),
			CandidatePhysicalWireNodes.WiresThroughNodes.Num()
		)
	);
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BeginTransaction()
{
	const FText TransactionDescription =
		RoutesWires() ? LOCTEXT("FormatAndRouteK2GraphTransaction", "Format and Route Blueprint Graph")
					  : LOCTEXT("FormatK2GraphTransaction", "Format Blueprint Graph");
	GraphPackage = Graph.GetOutermost();
	bPackageWasDirty = GraphPackage != nullptr && GraphPackage->IsDirty();
	bCallerOwnsTransaction = TransactionOwner == EK2TransactionOwner::Caller;
	bOwnsOutermostTransaction = bCallerOwnsTransaction || (GEditor != nullptr && !GEditor->IsTransactionActive());
	if (RoutesWires() && !bOwnsOutermostTransaction)
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT(
			"Format with wire routing was refused because it was called inside another transaction, where a "
			"routing failure could not be rolled back on its own. Nothing was changed."
		);
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return EStep::Finished;
	}
	Transaction.Emplace(TransactionDescription);
	if (!Transaction->IsOutstanding())
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = UndoUnavailableMessage;
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return EStep::Finished;
	}
	TransactionId = bCallerOwnsTransaction ? FGuid() : GetTopTransactionId();
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyNodeAndCommentMoves()
{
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
	return EStep::Continue;
}

namespace
{
void CopyCommentAppearance(const UEdGraphNode_Comment& Source, UEdGraphNode_Comment& Piece)
{
	Piece.NodeComment = Source.NodeComment;
	Piece.CommentColor = Source.CommentColor;
	Piece.FontSize = Source.FontSize;
	Piece.bCommentBubbleVisible_InDetailsPanel = Source.bCommentBubbleVisible_InDetailsPanel;
	Piece.bColorCommentBubble = Source.bColorCommentBubble;
	Piece.bCommentBubbleVisible = Source.bCommentBubbleVisible;
	Piece.bCommentBubblePinned = Source.bCommentBubblePinned;
	Piece.MoveMode = Source.MoveMode;
	Piece.CommentDepth = Source.CommentDepth;
}

[[nodiscard]]
FSlateRect SlateRectOf(const FBox2D& Bounds)
{
	return FSlateRect(
		static_cast<float>(Bounds.Min.X),
		static_cast<float>(Bounds.Min.Y),
		static_cast<float>(Bounds.Max.X),
		static_cast<float>(Bounds.Max.Y)
	);
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyCommentSplits()
{
	TSet<UEdGraphNode_Comment*> RewrittenSources;
	for (UEdGraphNode_Comment* const Source : MembershipRewrites)
	{
		if (RewrittenSources.Contains(Source)) { continue; }
		RewrittenSources.Add(Source);
		Source->Modify();
		ResetToRecordedMembers(*Source);
	}
	for (const FCommentSplit& Split : CommentSplits)
	{
		if (!RewrittenSources.Contains(Split.Source))
		{
			RewrittenSources.Add(Split.Source);
			ResetToRecordedMembers(*Split.Source);
		}
		CreateCommentPiece(Split);
	}
	Result.CreatedCommentCount = CommentSplits.Num();
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::ResetToRecordedMembers(UEdGraphNode_Comment& Comment)
{
	Comment.ClearNodesUnderComment();
	for (UEdGraphNode* Member : CommentRecords[CommentRecordIndices.FindChecked(&Comment)].Members)
	{
		Comment.AddNodeUnderComment(Member);
	}
}

void FK2GraphFormatter::FFormatRun::CreateCommentPiece(const FCommentSplit& Split)
{
	UEdGraphNode_Comment& Piece = NewCommentNode(Split.Name);
	CopyCommentAppearance(*Split.Source, Piece);
	Piece.SetBounds(SlateRectOf(Split.Bounds));
	for (UEdGraphNode* Member : Split.Members)
	{
		Piece.AddNodeUnderComment(Member);
	}
	RecordSplitOrigin(Piece, *Split.Source);
}

UEdGraphNode_Comment& FK2GraphFormatter::FFormatRun::NewCommentNode(const FName Name)
{
	EObjectFlags ObjectFlags = RF_Transactional;
	if (Graph.HasAnyFlags(RF_Transient)) { ObjectFlags |= RF_Transient; }
	UEdGraphNode_Comment* Piece = NewObject<UEdGraphNode_Comment>(&Graph, Name, ObjectFlags);
	Graph.Nodes.Add(Piece);
	Piece->CreateNewGuid();
	Piece->PostPlacedNewNode();
	Piece->AllocateDefaultPins();
	return *Piece;
}

void FK2GraphFormatter::FFormatRun::RecordSplitOrigin(const UEdGraphNode_Comment& Piece, const UEdGraphNode_Comment& Source)
{
	if (GraphPackage == nullptr) { return; }
	FMetaData& MetaData = GraphPackage->GetMetaData();
	MetaData.SetValue(&Piece, CommentSplitOfMetadataKey, *Source.NodeGuid.ToString(EGuidFormats::Digits));
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyReroutes()
{
	if (RoutesWires())
	{
		const TSet<const UEdGraphNode*> KnotsBeforeApply = KnotsInGraph(Graph);
		RerouteResult = FK2RerouteRouter::ApplyPlan(Graph, ReroutePlan);
		if (RerouteResult.RoutedWires < ReroutePlan.Routes.Num()) { DetachSkippedRoutes(KnotsBeforeApply); }
		Result.RoutedWireCount = RerouteResult.RoutedWires;
		Result.CreatedKnotCount = RerouteResult.CreatedKnots;
		Result.SkippedRerouteWireCount = SafetySkippedRerouteWireCount + RerouteResult.SkippedWires;
		Result.Diagnostics.Append(RerouteResult.Diagnostics);
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::DetachSkippedRoutes(const TSet<const UEdGraphNode*>& KnotsBeforeApply)
{
	for (const FPlannedReroute& PlannedRoute : ReroutePlan.Routes)
	{
		if (RouteInstallOf(PlannedRoute, KnotsBeforeApply) == ERouteInstall::Installed) { continue; }
		FAdapterEdgeRecord* ReadabilityEdge =
			ReadabilityEdgeRecords.FindByPredicate([&PlannedRoute](const FAdapterEdgeRecord& Edge)
												   { return Edge.Key == PlannedRoute.Edge.StableKey; });
		if (ReadabilityEdge != nullptr) { ReadabilityEdge->PlannedRouteWaypoints.Reset(); }
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RollBackFailedReroutes()
{
	if (RerouteResult.HasFatalError() && bOwnsOutermostTransaction && Transaction->IsOutstanding())
	{
		Transaction.Reset();
		if (bCallerOwnsTransaction)
		{
			Result.bCallerMustRollBack = true;
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.RoutedWireCount = 0;
			Result.CreatedKnotCount = 0;
			Result.CreatedCommentCount = 0;
			Result.Message = TEXT("A reroute boundary failed and its original direct link could not be restored.");
			return EStep::Finished;
		}
		const EOwnUndo Undo = UndoOwnTransaction(Transaction, TransactionId);
		const bool bRolledBack = Undo != EOwnUndo::Failed;
		Graph.NotifyGraphChanged();
		Result.Status = EK2FormatStatus::LayoutFailed;
		if (bRolledBack)
		{
			if (GraphPackage != nullptr && !bPackageWasDirty) { GraphPackage->SetDirtyFlag(false); }
			if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
			Result.RoutedWireCount = 0;
			Result.CreatedKnotCount = 0;
			Result.CreatedCommentCount = 0;
		}
		else
		{
			Graph.MarkPackageDirty();
			Result.MovedNodeCount = NodeChanges.Num();
			Result.ResizedCommentCount = CommentChanges.Num();
		}
		Result.Message =
			Undo == EOwnUndo::NothingRecorded
				? TEXT("A reroute boundary failed; the format had recorded no change, so the Undo history was left as it was.")
			: bRolledBack
				? TEXT("A reroute boundary failed and its original direct link could not be restored; the whole format was rolled back.")
				: TEXT(
					  "A reroute boundary failed and its original direct link could not be restored, and automatic "
					  "rollback failed. "
					  "Use Undo now."
				  );
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ScoreAppliedLayout()
{
	const int32 PlannedRoutes = ReroutePlan.Routes.Num();
	if (!RoutesWires() || !ReadabilityContext.IsSet() || RerouteResult.RoutedWires >= PlannedRoutes)
	{
		return EStep::Continue;
	}
	const FReadabilityMetrics Applied =
		EvaluateReadabilityCandidate((*ReadabilityContext), CandidateReadabilityPositions, EWirePaths::Planned).Metrics;
	Result.FormattedReadabilityPenalty = ComputeReadabilityPenalty(MakeReadabilityScoreTerms(Applied), LayoutCellSize);
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Score: %d of %d planned reroutes were installed; readability penalty planned %.2f, applied %.2f."),
			RerouteResult.RoutedWires,
			PlannedRoutes,
			Result.PlannedReadabilityPenalty.Get(0.0),
			Result.FormattedReadabilityPenalty.GetValue()
		)
	);
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::FinishWhenUnmodified()
{
	Result.MovedNodeCount = NodeChanges.Num();
	Result.ResizedCommentCount = CommentChanges.Num();
	if (!Result.WasModified() && !RerouteResult.HasFatalError())
	{
		if (bCallerOwnsTransaction) { Transaction.Reset(); }
		else
		{
			Transaction->Cancel();
		}
		if (GraphPackage != nullptr && !bPackageWasDirty) { GraphPackage->SetDirtyFlag(false); }
		Result.Status = EK2FormatStatus::NoChanges;
		Result.bSafetyRejected = bPrimaryLayoutRejected;
		if (bPrimaryLayoutRejected)
		{
			Result.Message = TEXT("No safe formatting improvement was available; the authored graph was unchanged.");
		}
		else
		{
			Result.Message = RoutesWires() ? TEXT("The graph is already formatted and no wires required safe rerouting.")
										   : TEXT("The graph is already formatted.");
		}
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ClearCommentMetadata()
{
	for (const FCommentRecord& Record : CommentRecords)
	{
		UPackage* const CommentPackage = Record.Comment->GetOutermost();
		if (CommentPackage == nullptr) { continue; }
		FMetaData& MetaData = CommentPackage->GetMetaData();
		if (MetaData.HasValue(Record.Comment, CommentNonMembersMetadataKey))
		{
			MetaData.RemoveValue(Record.Comment, CommentNonMembersMetadataKey);
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::MarkGraphModified()
{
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
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportOutcome()
{
	if (RerouteResult.HasFatalError())
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT(
			"A reroute boundary failed and its original direct link could not be restored, and no transaction "
			"was recorded to roll back. Check the graph and use Undo if available."
		);
		return EStep::Finished;
	}
	Result.Status = EK2FormatStatus::Formatted;
	Result.Message = FString::Printf(
		TEXT("Formatted %d node(s), resized %d comment(s), and created %d reroute node(s)."),
		Result.MovedNodeCount,
		Result.ResizedCommentCount,
		Result.CreatedKnotCount
	);
	return EStep::Finished;
}

bool FK2GraphFormatter::FFormatRun::IsCommentMember(const UEdGraphNode_Comment& Comment, const UEdGraphNode& Candidate) const
{
	if (const TSet<const UEdGraphNode*>* Absorbed = AbsorbedMembers.Find(&Comment))
	{
		if (Absorbed->Contains(&Candidate)) { return true; }
	}
	return IsOriginalCommentMember(Graph, Geometry, Comment, Candidate);
}

const FAdapterPinRecord* FK2GraphFormatter::FFormatRun::EnsurePinRecord(UEdGraphPin& RequiredPin)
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
}

int32 FK2GraphFormatter::FFormatRun::TidyComponentOf(const K2Layout::FPlannedNodePosition& LayoutNode, int32 PlannedIndex) const
{
	const int32 Component = RawTidyComponent(LayoutNode, PlannedIndex);
	const int32* Host = TidyComponentJoins.Find(Component);
	return Host != nullptr ? *Host : Component;
}

FSliceBoxes FK2GraphFormatter::FFormatRun::BuildSliceBoxes() const
{
	FSliceBoxes Boxes;
	if (SliceKeys.IsEmpty()) { return Boxes; }
	Boxes.Keys = SliceKeys;
	for (const TPair<const UEdGraphNode*, TArray<int32>>& Entry : SliceKeys)
	{
		UEdGraphNode* Node = const_cast<UEdGraphNode*>(Entry.Key);
		const FVector2D* Position = FinalNodePositions.Find(Node);
		const FVector2D* Size = PlannedNodeSizes.Find(Node);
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

namespace
{
[[nodiscard]]
TSet<FString> CommentGuidsOf(const TConstArrayView<const UEdGraphNode_Comment*> Comments)
{
	TSet<FString> Guids;
	for (const UEdGraphNode_Comment* Comment : Comments)
	{
		Guids.Add(Comment->NodeGuid.ToString(EGuidFormats::Digits));
	}
	return Guids;
}

[[nodiscard]]
FKnotNetBand& FindOrAddBand(TArray<FKnotNetBand>& Bands, TMap<FString, int32>& BandIndices, const FString& Key)
{
	if (const int32* Existing = BandIndices.Find(Key)) { return Bands[*Existing]; }
	const int32 Index = Bands.AddDefaulted();
	BandIndices.Add(Key, Index);
	Bands[Index].Top = TNumericLimits<double>::Max();
	Bands[Index].Bottom = TNumericLimits<double>::Lowest();
	return Bands[Index];
}

void ExtendBandReach(FKnotNetBand& Band, const double SliceGap)
{
	const double Reach = SliceGap + RerouteKnotHeight * 0.5 - 1.0;
	Band.Top -= Reach;
	Band.Bottom += Reach;
}

void MergeBandMemberBoxes(FKnotNetBand& Band, const double SliceGap)
{
	Band.MemberBoxes.Sort([](const FBox2D& Left, const FBox2D& Right) { return Left.Min.Y < Right.Min.Y; });
	for (const FBox2D& Member : Band.MemberBoxes)
	{
		if (Band.Boxes.IsEmpty() || Member.Min.Y - Band.Boxes.Last().Max.Y >= SliceGap) { Band.Boxes.Add(Member); }
		else
		{
			Band.Boxes.Last() += Member;
		}
	}
}

void PadBandBoxes(FKnotNetBand& Band, const double Padding)
{
	for (FBox2D& Slice : Band.Boxes)
	{
		Slice = Slice.ExpandBy(Padding);
	}
}
} // namespace

TArray<FKnotNetBand> FK2GraphFormatter::FFormatRun::BuildCommentBands() const
{
	if (!Style.bAuthoredRerouteStaysInComment) { return TArray<FKnotNetBand>(); }
	TArray<FKnotNetBand> Bands = GatherCommentBandMembers();
	Bands.RemoveAll([](const FKnotNetBand& Band) { return Band.Members.IsEmpty(); });
	const double SliceGap = 2.0 * LayoutCellSize;
	for (FKnotNetBand& Band : Bands)
	{
		ExtendBandReach(Band, SliceGap);
		MergeBandMemberBoxes(Band, SliceGap);
		PadBandBoxes(Band, static_cast<double>(Settings.K2CommentPadding));
	}
	return Bands;
}

TArray<FKnotNetBand> FK2GraphFormatter::FFormatRun::GatherCommentBandMembers() const
{
	const TArray<const UEdGraphNode_Comment*> Comments = CommentsInStableOrder(Graph);
	const TSet<FString> Guids = CommentGuidsOf(Comments);
	TArray<FKnotNetBand> Bands;
	TMap<FString, int32> BandIndices;
	for (const UEdGraphNode_Comment* Comment : Comments)
	{
		AddCommentBandMembers(*Comment, FindOrAddBand(Bands, BandIndices, ResolveCommentGroupKey(*Comment, Guids)));
	}
	return Bands;
}

bool FK2GraphFormatter::FFormatRun::IsCommentBandMember(
	const UEdGraphNode_Comment& Comment, const UEdGraphNode* Node, const FVector2D* Size
) const
{
	return Node != nullptr && Size != nullptr && !Node->IsA<UK2Node_Knot>() && !Node->IsA<UEdGraphNode_Comment>()
		&& IsCommentMember(Comment, *Node);
}

void FK2GraphFormatter::FFormatRun::AddCommentBandMembers(const UEdGraphNode_Comment& Comment, FKnotNetBand& Band) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		const FVector2D* Size = PlannedNodeSizes.Find(Planned.Key);
		if (!IsCommentBandMember(Comment, Planned.Key, Size)) { continue; }
		Band.Members.Add(Planned.Key);
		Band.Top = FMath::Min(Band.Top, Planned.Value.Y);
		Band.Bottom = FMath::Max(Band.Bottom, Planned.Value.Y + Size->Y);
		Band.MemberBoxes.Add(MakeNodeBox(Planned.Value, *Size));
	}
}

void FK2GraphFormatter::FFormatRun::BuildRerouteInputs()
{
	RerouteEdges.Reset();
	RerouteObstacles.Reset();
	RerouteEdges.Reserve(ReadabilityEdgeRecords.Num() + ValidatedGeneratedRoutes.Num());
	const FSliceBoxes RouteSlices = AvoidsOtherBranchPaths()
									  ? MakeSliceBoxesAt(RouteSliceKeys, CandidateReadabilityPositions, PlannedNodeSizes)
									  : FSliceBoxes();
	TSet<FString> AddedRerouteKeys;
	for (const FAdapterEdgeRecord& Edge : ReadabilityEdgeRecords)
	{
		if (!HasPlannedAnchor(*Edge.OutputPin) || !HasPlannedAnchor(*Edge.InputPin)) { continue; }
		AddPlannedRerouteEdge(Edge, RouteSlices);
		AddedRerouteKeys.Add(Edge.Key);
	}
	AddGeneratedRouteReservations(AddedRerouteKeys);
	AddRerouteObstacles();
}

bool FK2GraphFormatter::FFormatRun::AvoidsOtherBranchPaths() const
{ return RouteSliceLanes != ERoutesAvoidOtherBranchPaths::Off; }

bool FK2GraphFormatter::FFormatRun::HasPlannedAnchor(const UEdGraphPin& Pin) const
{ return CandidateReadabilityPositions.Contains(Pin.GetOwningNodeUnchecked()) && PinRecords.Contains(&Pin); }

FVector2D FK2GraphFormatter::FFormatRun::PlannedAnchorOf(const UEdGraphPin& Pin) const
{
	return CandidateReadabilityPositions.FindChecked(Pin.GetOwningNodeUnchecked()) + PinRecords.FindChecked(&Pin).Offset;
}

TOptional<int32> FK2GraphFormatter::FFormatRun::PlannedComponentOf(UEdGraphNode* Node) const
{
	const int32* PlannedIndex = PlannedNodeIndices.Find(Node);
	if (PlannedIndex == nullptr) { return {}; }
	return PlannedNodes[*PlannedIndex].ComponentIndex;
}

bool FK2GraphFormatter::FFormatRun::IsReservationOnly(const FAdapterEdgeRecord& Edge) const
{
	UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	const bool bOutsideScope = !Scope.Contains(OutputNode) || !Scope.Contains(InputNode);
	const bool bNewInputWire = !Edge.bExistingGeneratedRoute && IsInputWire(*Edge.OutputPin, *Edge.InputPin);
	const bool bOnAuthoredLane = AuthoredLaneKnots.Contains(OutputNode) || AuthoredLaneKnots.Contains(InputNode);
	return bOutsideScope || bNewInputWire || bOnAuthoredLane || StaircaseExecEdgeKeys.Contains(Edge.Key);
}

void FK2GraphFormatter::FFormatRun::AddPlannedRerouteEdge(const FAdapterEdgeRecord& Edge, const FSliceBoxes& RouteSlices)
{
	UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	FRerouteEdge& RerouteEdge = RerouteEdges.AddDefaulted_GetRef();
	RerouteEdge.OutputPin = Edge.OutputPin;
	RerouteEdge.InputPin = Edge.InputPin;
	RerouteEdge.OutputAnchor = PlannedAnchorOf(*Edge.OutputPin);
	RerouteEdge.InputAnchor = PlannedAnchorOf(*Edge.InputPin);
	RerouteEdge.StableKey = Edge.Key;
	RerouteEdge.bExecution = Edge.bExecution;
	RerouteEdge.Tangents.Output = KnotTangentOf(OutputNode, PinRecords, CandidateReadabilityPositions);
	RerouteEdge.Tangents.Input = KnotTangentOf(InputNode, PinRecords, CandidateReadabilityPositions);
	RerouteEdge.bExistingGeneratedRoute = Edge.bExistingGeneratedRoute;
	RerouteEdge.bReservationOnly = IsReservationOnly(Edge);
	SetPreferredRoute(RerouteEdge, Edge);
	if (Style.bColumnReroutes && !Edge.bExistingGeneratedRoute && !bUsedConservativeFallback)
	{
		SetColumnLanes(RerouteEdge);
	}
	if (AvoidsOtherBranchPaths() && !Edge.bExistingGeneratedRoute && !RouteSlices.Keys.IsEmpty())
	{
		SetBranchPathLanes(RerouteEdge, RouteSlices);
	}
	RerouteEdge.RankSpan = RankSpanOf(RerouteEdge);
}

void FK2GraphFormatter::FFormatRun::SetPreferredRoute(FRerouteEdge& RerouteEdge, const FAdapterEdgeRecord& Edge)
{
	if (Edge.bExistingGeneratedRoute)
	{
		KeepGeneratedRoute(RerouteEdge, Edge);
		return;
	}
	if (bUsedConservativeFallback) { return; }
	if (Edge.bExecution) { FollowExecutionCoreRoute(RerouteEdge); }
	else
	{
		FollowDataCoreLane(RerouteEdge);
	}
}

void FK2GraphFormatter::FFormatRun::KeepGeneratedRoute(FRerouteEdge& RerouteEdge, const FAdapterEdgeRecord& Edge)
{
	RerouteEdge.PreferredWaypoints = !Edge.PlannedRouteWaypoints.IsEmpty() ? Edge.PlannedRouteWaypoints
																		   : Edge.ExistingRouteWaypoints;
	if (RerouteEdge.PreferredWaypoints.IsEmpty())
	{
		Result.Diagnostics.Add(FString::Printf(TEXT("Could not validate the generated reroute chain for '%s'."), *Edge.Key));
	}
}

void FK2GraphFormatter::FFormatRun::FollowExecutionCoreRoute(FRerouteEdge& RerouteEdge) const
{
	const TArray<FVector2D>* CoreWaypoints = ExecutionRouteWaypoints.Find(RerouteEdge.StableKey);
	const TOptional<int32> Component = PlannedComponentOf(RerouteEdge.OutputPin->GetOwningNodeUnchecked());
	if (CoreWaypoints == nullptr || !Component.IsSet()) { return; }
	const FVector2D RouteOffset = AnchorOffset + FVector2D(0.0, ComponentVerticalShifts.FindRef(*Component));
	if (Style.bColumnReroutes && !CoreWaypoints->IsEmpty())
	{
		RerouteEdge.PreferredLaneY = (*CoreWaypoints)[0].Y + RouteOffset.Y;
		return;
	}
	RerouteEdge.PreferredWaypoints.Reserve(CoreWaypoints->Num());
	for (const FVector2D& Waypoint : *CoreWaypoints)
	{
		RerouteEdge.PreferredWaypoints.Add(Waypoint + RouteOffset);
	}
}

void FK2GraphFormatter::FFormatRun::FollowDataCoreLane(FRerouteEdge& RerouteEdge) const
{
	const TArray<FVector2D>* CoreWaypoints = DataRouteWaypoints.Find(RerouteEdge.StableKey);
	const TOptional<int32> Component = PlannedComponentOf(RerouteEdge.OutputPin->GetOwningNodeUnchecked());
	if (CoreWaypoints == nullptr || CoreWaypoints->IsEmpty() || !Component.IsSet()) { return; }
	RerouteEdge.PreferredLaneY = (*CoreWaypoints)[0].Y + AnchorOffset.Y + ComponentVerticalShifts.FindRef(*Component);
}

void FK2GraphFormatter::FFormatRun::SetColumnLanes(FRerouteEdge& RerouteEdge) const
{
	const TOptional<int32> OutputComponent = PlannedComponentOf(RerouteEdge.OutputPin->GetOwningNodeUnchecked());
	const TOptional<int32> InputComponent = PlannedComponentOf(RerouteEdge.InputPin->GetOwningNodeUnchecked());
	if (!OutputComponent.IsSet() || !InputComponent.IsSet()) { return; }
	RerouteEdge.ColumnSpans = MergeCloseSpans(ColumnsBetweenAnchors(RerouteEdge, *OutputComponent, *InputComponent));
	const bool bBackwardWire = RerouteEdge.InputAnchor.X <= RerouteEdge.OutputAnchor.X;
	if (bBackwardWire || *OutputComponent != *InputComponent)
	{
		AddGutterLanes(RerouteEdge, *OutputComponent, *InputComponent);
	}
}

TArray<FVector2D> FK2GraphFormatter::FFormatRun::ColumnsBetweenAnchors(
	const FRerouteEdge& RerouteEdge, const int32 OutputComponent, const int32 InputComponent
) const
{
	const double SpanLeft = FMath::Min(RerouteEdge.InputAnchor.X, RerouteEdge.OutputAnchor.X);
	const double SpanRight = FMath::Max(RerouteEdge.InputAnchor.X, RerouteEdge.OutputAnchor.X);
	TArray<FVector2D> Spans;
	for (const K2Layout::FPlannedColumn& Column : LayoutPlan.Columns)
	{
		if (Column.ComponentIndex != OutputComponent && Column.ComponentIndex != InputComponent) { continue; }
		const double Left = Column.Left + AnchorOffset.X;
		const double Right = Column.Right + AnchorOffset.X;
		if (Left > SpanLeft && Right < SpanRight) { Spans.Add(FVector2D(Left, Right)); }
	}
	Spans.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X; });
	return Spans;
}

TArray<FVector2D> FK2GraphFormatter::FFormatRun::MergeCloseSpans(const TConstArrayView<FVector2D> Spans)
{
	TArray<FVector2D> Merged;
	for (const FVector2D& Span : Spans)
	{
		if (!Merged.IsEmpty() && Span.X <= Merged.Last().Y + 2.0 * RerouteKnotWidth)
		{
			Merged.Last().Y = FMath::Max(Merged.Last().Y, Span.Y);
		}
		else
		{
			Merged.Add(Span);
		}
	}
	return Merged;
}

void FK2GraphFormatter::FFormatRun::AddGutterLanes(
	FRerouteEdge& RerouteEdge, const int32 OutputComponent, const int32 InputComponent
) const
{
	for (const int32 Component : { InputComponent, OutputComponent })
	{
		const FBox2D* Bounds = ResolvedComponentBounds.Find(Component);
		if (Bounds == nullptr) { continue; }
		RerouteEdge.GutterLanesY.AddUnique(Bounds->Max.Y + LayoutCellSize);
		RerouteEdge.GutterLanesY.AddUnique(Bounds->Min.Y - LayoutCellSize);
		if (OutputComponent == InputComponent) { continue; }
		TArray<double>& Lanes = Component == OutputComponent ? RerouteEdge.OutputGutterLanesY
															 : RerouteEdge.InputGutterLanesY;
		Lanes = { Bounds->Min.Y - LayoutCellSize, Bounds->Max.Y + LayoutCellSize };
	}
}

void FK2GraphFormatter::FFormatRun::SetBranchPathLanes(FRerouteEdge& RerouteEdge, const FSliceBoxes& RouteSlices) const
{
	const UEdGraphNode* OutputNode = RerouteEdge.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* InputNode = RerouteEdge.InputPin->GetOwningNodeUnchecked();
	const TArray<const UEdGraphNode*> Ends{ OutputNode, InputNode };
	RerouteEdge.ForeignSliceBoxes = ForeignSliceBoxes(&RouteSlices, Ends);
	const FBox2D Home = HomeSliceBox(RouteSlices, OutputNode, InputNode);
	if (!Home.bIsValid) { return; }
	const double Offset = RouteSliceLanes == ERoutesAvoidOtherBranchPaths::OnWithCellClearance
							? LayoutCellSize
							: static_cast<double>(Settings.K2ObstacleClearance) + 1.0;
	RerouteEdge.HomeSliceLanesY = {
		FMath::CeilToDouble((Home.Max.Y + Offset) / LayoutCellSize) * LayoutCellSize,
		FMath::FloorToDouble((Home.Min.Y - Offset) / LayoutCellSize) * LayoutCellSize,
	};
}

int32 FK2GraphFormatter::FFormatRun::RankSpanOf(const FRerouteEdge& RerouteEdge) const
{
	const int32* OutputRank = ExecutionRanks.Find(RerouteEdge.OutputPin->GetOwningNodeUnchecked());
	const int32* InputRank = ExecutionRanks.Find(RerouteEdge.InputPin->GetOwningNodeUnchecked());
	if (OutputRank != nullptr && InputRank != nullptr && *OutputRank != INDEX_NONE && *InputRank != INDEX_NONE)
	{
		return FMath::Abs(*InputRank - *OutputRank);
	}
	const double RankWidth = FMath::Max(1.0, static_cast<double>(Settings.K2HorizontalSpacing));
	return FMath::RoundToInt(FMath::Abs(RerouteEdge.InputAnchor.X - RerouteEdge.OutputAnchor.X) / RankWidth);
}

void FK2GraphFormatter::FFormatRun::AddGeneratedRouteReservations(const TSet<FString>& AddedRerouteKeys)
{
	TArray<FString> ValidatedRouteKeys;
	ValidatedGeneratedRoutes.GetKeys(ValidatedRouteKeys);
	ValidatedRouteKeys.Sort();
	for (const FString& StableKey : ValidatedRouteKeys)
	{
		if (AddedRerouteKeys.Contains(StableKey)) { continue; }
		AddGeneratedRouteReservation(StableKey, ValidatedGeneratedRoutes.FindChecked(StableKey));
	}
}

void FK2GraphFormatter::FFormatRun::AddGeneratedRouteReservation(const FString& StableKey, const FValidatedGeneratedRoute& ExistingRoute)
{
	UEdGraphNode* OutputNode = ExistingRoute.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* InputNode = ExistingRoute.InputPin->GetOwningNodeUnchecked();
	FRerouteEdge& Reservation = RerouteEdges.AddDefaulted_GetRef();
	Reservation.OutputPin = ExistingRoute.OutputPin;
	Reservation.InputPin = ExistingRoute.InputPin;
	Reservation.OutputAnchor = FinalOrAuthoredPosition(*OutputNode) + RoutePinOffset(*ExistingRoute.OutputPin);
	Reservation.InputAnchor = FinalOrAuthoredPosition(*InputNode) + RoutePinOffset(*ExistingRoute.InputPin);
	Reservation.StableKey = StableKey;
	Reservation.PreferredWaypoints = ExistingRoute.Waypoints;
	Reservation.bExecution = IsExecutionPin(*ExistingRoute.OutputPin);
	Reservation.Tangents.Output = KnotTangentOf(OutputNode, PinRecords, CandidateReadabilityPositions);
	Reservation.Tangents.Input = KnotTangentOf(InputNode, PinRecords, CandidateReadabilityPositions);
	Reservation.bExistingGeneratedRoute = true;
}

FVector2D FK2GraphFormatter::FFormatRun::FinalOrAuthoredPosition(const UEdGraphNode& Node) const
{
	if (const FVector2D* Final = FinalNodePositions.Find(&Node)) { return *Final; }
	return FVector2D(static_cast<double>(Node.NodePosX), static_cast<double>(Node.NodePosY));
}

FVector2D FK2GraphFormatter::FFormatRun::RoutePinOffset(const UEdGraphPin& Pin) const
{
	if (const FAdapterPinRecord* Existing = PinRecords.Find(&Pin)) { return Existing->Offset; }
	const UEdGraphNode& Node = *Pin.GetOwningNodeUnchecked();
	return ResolvePinOffset(Pin, Geometry, ResolveNodeSize(Node, Geometry), EarlierPinsInDirection(Pin));
}

int32 FK2GraphFormatter::FFormatRun::EarlierPinsInDirection(const UEdGraphPin& Pin)
{
	int32 Earlier = 0;
	for (const UEdGraphPin* Candidate : Pin.GetOwningNodeUnchecked()->Pins)
	{
		if (Candidate == &Pin) { break; }
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction) { ++Earlier; }
	}
	return Earlier;
}

void FK2GraphFormatter::FFormatRun::AddRerouteObstacles()
{
	RerouteObstacles.Reserve(Graph.Nodes.Num());
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* GraphNode = GraphNodePointer.Get();
		if (GraphNode == nullptr || GraphNode->IsA<UEdGraphNode_Comment>()) { continue; }
		FRerouteObstacle& Obstacle = RerouteObstacles.AddDefaulted_GetRef();
		Obstacle.Node = GraphNode;
		Obstacle.Bounds = FinalBounds(*GraphNode);
	}
}

FRerouteSettings FK2GraphFormatter::FFormatRun::MakeRerouteSettings() const
{
	FRerouteSettings RerouteSettings;
	RerouteSettings.ObstacleClearance = static_cast<double>(Settings.K2ObstacleClearance);
	RerouteSettings.ChannelSpacing = static_cast<double>(Settings.K2RoutingChannelSpacing);
	RerouteSettings.MaxKnotsPerWire = Settings.K2MaxGeneratedKnots;
	RerouteSettings.LongDataWireRankThreshold = Settings.K2LongDataWireRankThreshold;
	RerouteSettings.PlanningWorkBudget = Settings.K2RoutingPlanningWorkBudget;
	RerouteSettings.bRouteDataWires = Settings.bRouteDataWires;
	RerouteSettings.bColumnReroutes = Style.bColumnReroutes;
	RerouteSettings.WireCheckShape = WireCheckShapeOf(Style);
	RerouteSettings.bReplaceExclusiveSourceLink = CVarAllowExecOutputReroutes.GetValueOnAnyThread() != 0;
	const auto SkipFar =
		static_cast<ESkipFarSegmentPairs>(ReadChoiceSwitch(CVarSkipFarSegmentPairs, SkipFarSegmentPairsChoices, 0));
	RerouteSettings.bSkipFarSegmentPairs = SkipFar == ESkipFarSegmentPairs::On;
	RerouteSettings.bRetryObstructedSkipFar = SkipFar == ESkipFarSegmentPairs::RetryBackwardOrUnderNode
										   || SkipFar == ESkipFarSegmentPairs::RetryBackward;
	RerouteSettings.bRetryBackwardOnly = SkipFar == ESkipFarSegmentPairs::RetryBackward;
	const auto StrictUnderNode = static_cast<EStrictWireUnderNodeTest>(
		ReadChoiceSwitch(CVarStrictWireUnderNodeTest, StrictWireUnderNodeTestChoices, 0)
	);
	RerouteSettings.bObstructionLikeScorecard = StrictUnderNode != EStrictWireUnderNodeTest::Off;
	RerouteSettings.bNearMissNeedsFewerCrossings = StrictUnderNode == EStrictWireUnderNodeTest::OnAndTryNearWires;
	RerouteSettings.AvoidOtherBranchPaths = ReadRoutesAvoidOtherBranchPaths();
	RerouteSettings.bLaneIntervalColoring = CVarLaneTakesFirstFreeRow.GetValueOnAnyThread() != 0;
	RerouteSettings.bDropsClearEndpoints = CVarRerouteDropClearsEndNode.GetValueOnAnyThread() != 0;
	RerouteSettings.bGutterCorridorRoutes = CVarRouteThroughGapsBetweenGroups.GetValueOnAnyThread() != 0;
	// WORKAROUND: Tidy moves these merge lanes one cell on press two (BP_AdvancedInteract, tidy_v2ac).
	RerouteSettings.bAllowMergeInputs = CVarRerouteExecMergeInputs.GetValueOnAnyThread() != 0 && !bTidyFromDocument;
	return RerouteSettings;
}

FK2GraphFormatter::FFormatRun::ECommentBounds FK2GraphFormatter::FFormatRun::ComputeCommentBounds(const int32 CommentIndex)
{
	FCommentRecord& Record = CommentRecords[CommentIndex];
	if (Record.Visit == ECommentVisit::Done) { return ECommentBounds::Planned; }
	if (Record.Visit == ECommentVisit::InProgress)
	{
		Result.Diagnostics.Add(
			FString::Printf(TEXT("Ignored cyclic comment membership at '%s'."), *Record.Comment->GetName())
		);
		return ECommentBounds::Cyclic;
	}
	Record.Visit = ECommentVisit::InProgress;
	FCommentContent Content;
	Content.bAllKept = bKeepAuthoredFrames && !Record.Members.IsEmpty();
	for (UEdGraphNode* Member : Record.Members)
	{
		AddMemberContent(*Member, Content);
	}
	Record.PlannedBounds = Content.Bounds.bIsValid
							 ? InflateBox(Content.Bounds, static_cast<double>(Settings.K2CommentPadding))
							 : Record.OriginalBounds;
	if (Content.bAllKept && Content.KeptShift.IsSet() && Content.Bounds.bIsValid)
	{
		Record.PlannedBounds =
			KeptFrameBounds(Record.OriginalBounds.ShiftBy(*Content.KeptShift), Record.PlannedBounds, Content.Bounds);
		Record.KeptBlockShift = Content.KeptShift;
	}
	Record.Visit = ECommentVisit::Done;
	CommentApplicationOrder.Add(CommentIndex);
	return ECommentBounds::Planned;
}

void FK2GraphFormatter::FFormatRun::FCommentContent::NoteKept(const FVector2D& Shift)
{
	bAllKept &= !KeptShift.IsSet() || KeptShift->Equals(Shift);
	KeptShift = Shift;
}

TOptional<int32> FK2GraphFormatter::FFormatRun::NestedCommentIndexOf(UEdGraphNode& Member) const
{
	UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(&Member);
	if (Comment == nullptr) { return {}; }
	const int32* Index = CommentRecordIndices.Find(Comment);
	if (Index == nullptr) { return {}; }
	return *Index;
}

void FK2GraphFormatter::FFormatRun::AddMemberContent(UEdGraphNode& Member, FCommentContent& Content)
{
	const TOptional<int32> NestedIndex = NestedCommentIndexOf(Member);
	if (NestedIndex.IsSet()) { AddNestedCommentContent(*NestedIndex, Content); }
	else
	{
		AddMemberNodeContent(Member, Content);
	}
}

void FK2GraphFormatter::FFormatRun::AddNestedCommentContent(const int32 NestedIndex, FCommentContent& Content)
{
	if (ComputeCommentBounds(NestedIndex) == ECommentBounds::Planned)
	{
		Content.Bounds += CommentRecords[NestedIndex].PlannedBounds;
	}
	const TOptional<FVector2D>& NestedShift = CommentRecords[NestedIndex].KeptBlockShift;
	if (NestedShift.IsSet()) { Content.NoteKept(*NestedShift); }
	else
	{
		Content.bAllKept = false;
	}
}

void FK2GraphFormatter::FFormatRun::AddMemberNodeContent(UEdGraphNode& Member, FCommentContent& Content) const
{
	const FVector2D* PinnedPosition = Content.bAllKept ? TidyPinnedPositions->Find(&Member) : nullptr;
	const FVector2D* FinalPosition = FinalNodePositions.Find(&Member);
	if (PinnedPosition != nullptr && FinalPosition != nullptr) { Content.NoteKept(*FinalPosition - *PinnedPosition); }
	else
	{
		Content.bAllKept = false;
	}
	Content.Bounds += FinalBounds(Member);
}

FBox2D FK2GraphFormatter::FFormatRun::KeptFrameBounds(FBox2D Kept, const FBox2D& Fitted, const FBox2D& Content) const
{
	const auto Down = [this](const double Value) { return FMath::FloorToDouble(Value / GridSize) * GridSize; };
	const auto Up = [this](const double Value) { return FMath::CeilToDouble(Value / GridSize) * GridSize; };
	Kept.Min.X = FMath::Max(Kept.Min.X, Down(Fitted.Min.X));
	Kept.Min.Y = FMath::Max(Kept.Min.Y, Down(Fitted.Min.Y));
	Kept.Max.X = FMath::Min(Kept.Max.X, Up(Fitted.Max.X));
	Kept.Max.Y = FMath::Min(Kept.Max.Y, Up(Fitted.Max.Y));
	if (Content.Min.X < Kept.Min.X) { Kept.Min.X = Down(Content.Min.X); }
	if (Content.Min.Y < Kept.Min.Y) { Kept.Min.Y = Down(Content.Min.Y); }
	if (Content.Max.X > Kept.Max.X) { Kept.Max.X = Up(Content.Max.X); }
	if (Content.Max.Y > Kept.Max.Y) { Kept.Max.Y = Up(Content.Max.Y); }
	return Kept;
}

FBox2D FK2GraphFormatter::FFormatRun::FinalBounds(const UEdGraphNode& Node) const
{
	if (const UEdGraphNode_Comment* NodeComment = Cast<UEdGraphNode_Comment>(&Node))
	{
		if (const int32* Index = CommentRecordIndices.Find(NodeComment))
		{
			return CommentRecords[*Index].PlannedBounds;
		}
	}
	return PlannedNodeBox(Node);
}

FBox2D FK2GraphFormatter::FFormatRun::SnapToGrid(const FBox2D Box) const { return SnapBoxToGrid(Box, GridSize); }

void FK2GraphFormatter::FFormatRun::AbsorbEnclosed(
	const UEdGraphNode* Self, const TArray<UEdGraphNode*>& Members, FBox2D& Bounds, TArray<const UEdGraphNode*>& NonMembers
) const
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
}

FK2FormatResult FK2GraphFormatter::FormatInternal(const FFormatRequest& Request)
{
	FFormatRun Run(Request);
	return Run.Execute();
}
} // namespace GraphFormatter::K2

#undef LOCTEXT_NAMESPACE
