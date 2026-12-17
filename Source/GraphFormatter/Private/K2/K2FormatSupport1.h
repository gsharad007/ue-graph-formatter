// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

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

namespace GraphFormatter::K2
{
namespace Detail
{

struct FEntryIdentity
{
	EGraphEntryKind Kind{ EGraphEntryKind::None };
	FString Name;
};

[[nodiscard]]
FEntryIdentity ClassifyEntry(const UK2Node& Node, const UEdGraph& Graph);

inline constexpr double MinimumNodeExtent = 1.0;
inline constexpr double FallbackNodeWidth = 160.0;
inline constexpr double FallbackNodeHeight = 80.0;
inline constexpr double FallbackPinTop = 32.0;
inline constexpr double FallbackPinPitch = 24.0;
inline constexpr double ReadabilityEpsilon = 1.0;
inline constexpr double MaterialReadabilityRatio = 1.25;
inline constexpr int32 MaximumObstacleResolutionPasses = 4096;

[[nodiscard]]
inline constexpr double SteppedRow(const double FirstY, const double StepY, const int32 Row)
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
EWireCheckShape WireCheckShapeOf(const FGraphFormattingStyle& Style);

inline constexpr const TCHAR* UndoUnavailableMessage =
	TEXT("Format was refused because the editor is not recording Undo right now, for example while it loads a package. ")
		TEXT("Nothing was changed.");

[[nodiscard]]
FGuid GetTopTransactionId();

enum class EOwnUndo : uint8
{
	Undone,
	NothingRecorded,
	Failed,
};

[[nodiscard]]
EOwnUndo UndoOwnTransaction(TOptional<FScopedTransaction>& Transaction, const FGuid& TransactionId);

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
FString GuidKey(const TCHAR* Prefix, const FGuid& Guid);

[[nodiscard]]
int32 FindGraphNodeIndex(const UEdGraph& Graph, const UEdGraphNode& Node);

[[nodiscard]]
int32 FindNodePinIndex(const UEdGraphNode& Node, const UEdGraphPin& Pin);

[[nodiscard]]
FString MakeLegacyStableNodeKey(const UEdGraph& Graph, const UEdGraphNode& Node);

[[nodiscard]]
FString MakeStableNodeKey(const UEdGraph& Graph, const UEdGraphNode& Node);

[[nodiscard]]
FString MakeLegacyStablePinKey(const UEdGraphPin& Pin, const int32 PinOrdinal);

[[nodiscard]]
FString MakeStablePinKey(const UEdGraphPin& Pin, const int32 PinOrdinal);

[[nodiscard]]
bool IsExecutionPin(const UEdGraphPin& Pin);

[[nodiscard]]
FVector2D RectTopLeft(const FSlateRect& Rect);

[[nodiscard]]
FVector2D RectBottomRight(const FSlateRect& Rect);

[[nodiscard]]
FBox2D RectToBox(const FSlateRect& Rect);

[[nodiscard]]
FVector2D ResolveNodeSize(const UEdGraphNode& Node, const FGraphGeometrySnapshot& Geometry);

[[nodiscard]]
FVector2D ResolvePinOffset(
	const UEdGraphPin& Pin, const FGraphGeometrySnapshot& Geometry, const FVector2D NodeSize, const int32 DirectionOrdinal
);

[[nodiscard]]
FBox2D MakeNodeBox(const FVector2D Position, const FVector2D Size);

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
);

[[nodiscard]]
TOptional<FVector2D> PlannedPinAnchor(
	const UEdGraphPin& Pin,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
);

[[nodiscard]]
TOptional<FVector2D> AverageLinkedPlannedAnchor(
	const UEdGraphPin& Pin,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
);

[[nodiscard]]
EKnotTangent KnotTangentFromAnchors(
	const TOptional<FVector2D>& AverageLeft, const TOptional<FVector2D>& AverageRight, const TOptional<FVector2D>& Center
);

[[nodiscard]]
EKnotTangent KnotTangentOf(
	UEdGraphNode* Node,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
);

[[nodiscard]]
bool PinsShareRenderedTerminal(const UEdGraphPin* First, const UEdGraphPin* Second);

[[nodiscard]]
bool IsKnotNode(const UEdGraphNode* Node);

struct FKnotContact
{
	const FAdapterNodeRecord* Knot = nullptr;
	const UEdGraphNode* Semantic = nullptr;
};

[[nodiscard]]
TOptional<FKnotContact> KnotContactPair(const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second);

[[nodiscard]]
bool IsOppositePinOn(const UEdGraphPin* LinkedPin, const UEdGraphPin& KnotPin, const UEdGraphNode& Semantic);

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
);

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
bool IsKnotRecord(const FMeasuredNode& Node);

[[nodiscard]]
bool IsKnotCentreInside(const FBox2D& Knot, const FBox2D& Other);

[[nodiscard]]
bool IsVisibleNodeOverlap(const FMeasuredNode& First, const FMeasuredNode& Second);

[[nodiscard]]
bool VerticalRangesOverlap(const FBox2D& First, const FBox2D& Second);

[[nodiscard]]
double HorizontalGapBetween(const FBox2D& First, const FBox2D& Second);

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
int32 FindPinOrdinal(const UEdGraphPin& Pin);

[[nodiscard]]
TOptional<int32> DirectionOrdinalOf(const UEdGraphPin& Pin, const UEdGraphNode& Node);

[[nodiscard]]
TOptional<FVector2D> PhysicalPinAnchor(
	const UEdGraphPin& Pin, const FGraphGeometrySnapshot& Geometry, const TMap<UEdGraphNode*, FVector2D>& Positions
);

[[nodiscard]]
TOptional<FVector2D> AverageLinkedPhysicalAnchor(
	const UEdGraphPin& Pin, const FGraphGeometrySnapshot& Geometry, const TMap<UEdGraphNode*, FVector2D>& Positions
);

[[nodiscard]]
EKnotTangent PhysicalKnotTangentOf(
	const UEdGraphNode* Node, const FGraphGeometrySnapshot& Geometry, const TMap<UEdGraphNode*, FVector2D>& Positions
);

void ResolvePhysicalWirePaths(
	const UEdGraphPin& CandidateInput,
	const FGraphGeometrySnapshot& Geometry,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	TSet<const UEdGraphPin*>& Traversal,
	TArray<FVector2D>& Waypoints,
	TArray<FResolvedPhysicalWirePath>& OutPaths,
	EMeasurement& OutMeasurement
);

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
);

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
TConstArrayView<FVector2D> PolylineSegment(const TConstArrayView<FVector2D> Polyline, const int32 SegmentEnd);

[[nodiscard]]
bool SegmentsCross(const FPolylinePair& Pair, const int32 FirstSegment, const int32 SecondSegment);

[[nodiscard]]
int32 CountRenderedPolylineIntersections(
	TConstArrayView<FVector2D> First, TConstArrayView<FVector2D> Second, TConstArrayView<FVector2D> IgnoredSharedTerminals
);

[[nodiscard]]
double HitParameterAlong(const TConstArrayView<FVector2D> Segment, const TConstArrayView<FVector2D> OtherSegment);

[[nodiscard]]
FPolylineHit MakePolylineHit(const FPolylinePair& Pair, const int32 FirstSegment, const int32 SecondSegment);

[[nodiscard]]
TArray<FPolylineHit> CollectPolylineHits(const FPolylinePair& Pair);

void SortAndMergeCoincidentHits(TArray<FPolylineHit>& Hits);

[[nodiscard]]
TArray<FVector2D, TInlineAllocator<8>> PathBetweenHits(
	const TConstArrayView<FVector2D> First, const FPolylineHit& Previous, const FPolylineHit& Current
);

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
int32 CountUnwovenHitGroups(const TArray<FPolylineHit>& Hits, const TConstArrayView<FVector2D> First, const FWeaveProbe& Probe);

[[nodiscard]]
int32 CountWeaveFreePolylineIntersections(
	TConstArrayView<FVector2D> First,
	TConstArrayView<FVector2D> Second,
	TConstArrayView<FVector2D> IgnoredSharedTerminals,
	const double WeaveDistance
);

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

[[nodiscard]]
TSet<UEdGraphNode*> CollectExecutionRootNodes(const TConstArrayView<FAdapterNodeRecord> Nodes);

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

void MeasureRootDrift(const TSet<UEdGraphNode*>& Roots, const FRootPositions& Positions, FReadabilityMetrics& OutMetrics);

[[nodiscard]]
TArray<double> SortedOriginalRootXs(const TSet<UEdGraphNode*>& Roots, const FRootPositions& Positions);

[[nodiscard]]
double MedianOfSorted(const TArray<double>& Sorted);

[[nodiscard]]
double RootColumnDeviationIncrease(const TSet<UEdGraphNode*>& Roots, const FRootPositions& Positions, const double SharedColumn);

[[nodiscard]]
int32 CountRootOrderInversions(const TArray<UEdGraphNode*>& Roots, const FRootPositions& Positions);

void MeasureExecutionRootMovement(
	const TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& OriginalPositions,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const double LayoutCellSize,
	FReadabilityMetrics& OutMetrics
);

[[nodiscard]]
FReadabilityMetrics MeasureReadability(const FReadabilityLayout& Layout, const FReadabilityLimits& Limits);

[[nodiscard]]
bool IsMateriallyGreater(const double Candidate, const double Original, const double AbsoluteAllowance, const double Ratio);

[[nodiscard]]
bool ContainsNewKey(const TSet<FString>& Candidate, const TSet<FString>& Original);

[[nodiscard]]
FString FindFirstNewKey(const TSet<FString>& Candidate, const TSet<FString>& Original);

[[nodiscard]]
FString DescribeEdge(const FAdapterEdgeRecord& Edge);

[[nodiscard]]
FString DescribeCrossingPair(const FString& PairKey, TConstArrayView<FAdapterEdgeRecord> Edges);

[[nodiscard]]
FString FindHardReadabilityRegression(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
);

[[nodiscard]]
FString FindWireThroughNodeRegression(const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate);

inline constexpr int32 MaxWireNodeHitSamples = 6;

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
);

[[nodiscard]]
FString FindPhysicalWireNodeRegression(const FPhysicalWireNodeMetrics& Original, const FPhysicalWireNodeMetrics& Candidate);

[[nodiscard]]
FString FindBackwardDataRegression(const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize);

[[nodiscard]]
FReadabilityScoreTerms MakeReadabilityScoreTerms(const FReadabilityMetrics& Metrics);

[[nodiscard]]
int32 CountNewKeys(const TSet<FString>& Candidate, const TSet<FString>& Original);

[[nodiscard]]
FCrossingTradeoff EvaluateCrossingTradeoff(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
);

[[nodiscard]]
FString FindCrossingTradeoffRegression(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
);

extern TAutoConsoleVariable<int32> CVarLoopNodesOwnColumns;

extern TAutoConsoleVariable<int32> CVarBranchPathPullsTowardMainLine;

extern TAutoConsoleVariable<int32> CVarLaneReservesRerouteSpanOnly;

extern TAutoConsoleVariable<int32> CVarAllowExecOutputReroutes;

enum class ESkipFarSegmentPairs : uint8
{
	Off,
	On,
	RetryBackwardOrUnderNode,
	RetryBackward,
};

inline constexpr FGraphNamedChoice SkipFarSegmentPairsChoices[] = {
	{ TEXT("Off"),					  static_cast<int32>(ESkipFarSegmentPairs::Off)                      },
	{ TEXT("On"),					   static_cast<int32>(ESkipFarSegmentPairs::On)                       },
	{ TEXT("RetryBackwardOrUnderNode"), static_cast<int32>(ESkipFarSegmentPairs::RetryBackwardOrUnderNode) },
	{ TEXT("RetryBackward"),            static_cast<int32>(ESkipFarSegmentPairs::RetryBackward)            },
};
extern TAutoConsoleVariable<FString> CVarSkipFarSegmentPairs;

enum class EStrictWireUnderNodeTest : uint8
{
	Off,
	On,
	OnAndTryNearWires,
};

inline constexpr FGraphNamedChoice StrictWireUnderNodeTestChoices[] = {
	{ TEXT("Off"),               static_cast<int32>(EStrictWireUnderNodeTest::Off)               },
	{ TEXT("On"),                static_cast<int32>(EStrictWireUnderNodeTest::On)                },
	{ TEXT("OnAndTryNearWires"), static_cast<int32>(EStrictWireUnderNodeTest::OnAndTryNearWires) },
};
extern TAutoConsoleVariable<FString> CVarStrictWireUnderNodeTest;

extern TAutoConsoleVariable<int32> CVarNearMissLaneOnlyIfSiblingUnderNode;

inline constexpr FGraphNamedChoice RoutesAvoidOtherBranchPathsChoices[] = {
	{ TEXT("Off"),                 static_cast<int32>(ERoutesAvoidOtherBranchPaths::Off)                 },
	{ TEXT("On"),				  static_cast<int32>(ERoutesAvoidOtherBranchPaths::On)                  },
	{ TEXT("OnWithCellClearance"), static_cast<int32>(ERoutesAvoidOtherBranchPaths::OnWithCellClearance) },
};
extern TAutoConsoleVariable<FString> CVarRoutesAvoidOtherBranchPaths;

[[nodiscard]]
ERoutesAvoidOtherBranchPaths ReadRoutesAvoidOtherBranchPaths();

extern TAutoConsoleVariable<int32> CVarLaneTakesFirstFreeRow;

extern TAutoConsoleVariable<int32> CVarKeepAuthoredEventOrder;
extern TAutoConsoleVariable<int32> CVarSharedTargetMajoritySide;

extern TAutoConsoleVariable<int32> CVarRouteThroughGapsBetweenGroups;

extern TAutoConsoleVariable<int32> CVarRerouteDropClearsEndNode;

inline constexpr FGraphNamedChoice OrderGroupsByDataFlowChoices[] = {
	{ TEXT("Off"),				   static_cast<int32>(K2Layout::EOrderGroupsByDataFlow::Off)                   },
	{ TEXT("ProviderAboveReader"),   static_cast<int32>(K2Layout::EOrderGroupsByDataFlow::ProviderAboveReader)   },
	{ TEXT("ReadersFollowProvider"), static_cast<int32>(K2Layout::EOrderGroupsByDataFlow::ReadersFollowProvider) },
};
extern TAutoConsoleVariable<FString> CVarOrderGroupsByDataFlow;

extern TAutoConsoleVariable<int32> CVarAuthoredReroutesTryStraight;

extern TAutoConsoleVariable<int32> CVarAuthoredReroutesBetweenPinRows;
extern TAutoConsoleVariable<int32> CVarAuthoredReroutesTryOtherSide;

extern TAutoConsoleVariable<int32> CVarSharedInputUnderBranchNode;

extern TAutoConsoleVariable<int32> CVarAuthoredReroutesMayGoAbove;

extern TAutoConsoleVariable<int32> CVarAuthoredReroutesAvoidOtherBranchPaths;

extern TAutoConsoleVariable<int32> CVarEndNodeStepsSkipWireRows;

extern TAutoConsoleVariable<int32> CVarUnwiredGroupsShareRow;

inline constexpr FGraphNamedChoice GeneratedLanesMayGoAboveChoices[] = {
	{ TEXT("Off"),            0 },
	{ TEXT("LessTravel"),     1 },
	{ TEXT("FewerCrossings"), 2 },
};
extern TAutoConsoleVariable<FString> CVarGeneratedLanesMayGoAbove;

extern TAutoConsoleVariable<int32> CVarPreserveLayoutKeepsCommentEdges;

extern TAutoConsoleVariable<int32> CVarUnreadInputNeedsClearStack;

extern TAutoConsoleVariable<int32> CVarRerouteExecMergeInputs;

extern TAutoConsoleVariable<int32> CVarRetryLanesUntilStable;

extern TAutoConsoleVariable<float> CVarBackwardExecGrowthAllowanceCells;

[[nodiscard]]
bool IsAllowedBackwardExecGrowth(const FReadabilityMetrics& Accepted, const FReadabilityMetrics& Candidate, const double LayoutCellSize);

[[nodiscard]]
FString FindMonotonicStepRegression(
	const FReadabilityMetrics& Accepted, const FReadabilityMetrics& Candidate, const double LayoutCellSize
);

[[nodiscard]]
FString FindRootPreservationRegression(const FReadabilityMetrics& Candidate);

[[nodiscard]]
bool HasMaterialReadabilityImprovement(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
);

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
bool HasExecutionPin(const UEdGraphNode& Node);

[[nodiscard]]
FAuthoredNodeIndex IndexAuthoredNodes(TConstArrayView<FAdapterNodeRecord> Nodes);

[[nodiscard]]
double MedianRootColumn(TArray<double> RootXs, const double LayoutCellSize);

[[nodiscard]]
bool IsTranslatedBy(
	UEdGraphNode* Root, const FAdapterNodeRecord& Record, const double Translation, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions
);

void AddExecutionNeighbours(const UEdGraphNode& Node, const TSet<UEdGraphNode*>& AuthoredNodes, TArray<UEdGraphNode*>& Pending);

void SpreadTranslationAlongExecution(
	UEdGraphNode& Root, const double Translation, const TSet<UEdGraphNode*>& AuthoredNodes, TMap<UEdGraphNode*, double>& Translations
);

[[nodiscard]]
TOptional<double> AgreedNeighbourTranslation(const UEdGraphNode& Node, const TMap<UEdGraphNode*, double>& Translations);

[[nodiscard]]
ETranslationPass AdoptNeighbourTranslationsOnce(TConstArrayView<FAdapterNodeRecord> Nodes, TMap<UEdGraphNode*, double>& Translations);

void AdoptNeighbourTranslations(TConstArrayView<FAdapterNodeRecord> Nodes, TMap<UEdGraphNode*, double>& Translations);

[[nodiscard]]
TMap<UEdGraphNode*, double> ExpectedHorizontalTranslationsOf(
	TConstArrayView<FAdapterNodeRecord> Nodes, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions, const double LayoutCellSize
);

[[nodiscard]]
double NormalizedMovementOf(
	const FAdapterNodeRecord& Node, const FVector2D* CandidatePosition, const TMap<UEdGraphNode*, double>& Translations
);

[[nodiscard]]
FAuthoredMovement MeasureAuthoredMovement(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const TMap<UEdGraphNode*, double>& Translations,
	const double LocalMovementRadius
);

[[nodiscard]]
FVector2D CandidateOrOriginal(const FAdapterNodeRecord& Node, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions);

[[nodiscard]]
bool RowsOverlap(const double FirstTop, const double FirstHeight, const double SecondTop, const double SecondHeight);

[[nodiscard]]
bool IsHorizontalOrderSwapped(
	const FAdapterNodeRecord& Left, const FAdapterNodeRecord& Right, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions
);

[[nodiscard]]
bool PreservesAuthoredHorizontalOrder(TConstArrayView<FAdapterNodeRecord> Nodes, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions);

[[nodiscard]]
EOriginalTangle TangleOf(const FReadabilityMetrics& Original, const int32 NodeCount);

[[nodiscard]]
EReadabilityGain ReadabilityGainOf(const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize);

[[nodiscard]]
int32 LargeMovementAllowance(const int32 NodeCount, const EOriginalTangle Tangle, const EReadabilityGain Gain);

[[nodiscard]]
FString FindAuthoredMovementRegression(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const FReadabilityMetrics& OriginalReadability,
	const FReadabilityMetrics& CandidateReadability,
	const double LayoutCellSize,
	const EHorizontalSpacingGrowth SpacingGrowth = EHorizontalSpacingGrowth::Limited
);

[[nodiscard]]
FString FindReadabilityRegression(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize, const ELayoutIntent LayoutIntent
);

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
FReadabilityLimits LimitsFor(const FReadabilityRules& Rules, const EWirePaths WireRoutes);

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
);

struct FFallbackShapeLimits
{
	TMap<FString, double> MaximumInputWireLengths;
	FVector2D MaximumExtent = FVector2D::ZeroVector;
	double LayoutCellSize = 1.0;
};

inline constexpr double FallbackInputWireSlackCells = 2.0;
inline constexpr double FallbackExtentSlackCells = 8.0;

[[nodiscard]]
TOptional<double> MeasureInputWireLength(
	const FAdapterEdgeRecord& Edge,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
);

[[nodiscard]]
TOptional<FVector2D> MeasureSemanticExtent(TConstArrayView<FAdapterNodeRecord> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions);

[[nodiscard]]
FFallbackShapeLimits BuildFallbackShapeLimits(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& AuthoredPositions,
	const TMap<UEdGraphNode*, FVector2D>& PrimaryPositions,
	const double LayoutCellSize
);

[[nodiscard]]
FString FindFallbackShapeRegression(
	const FFallbackShapeLimits& Limits,
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
);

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
EK2FallbackOutcome RejectedFallbackOutcome(const FConservativeFallbackResult& Fallback);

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
ELaneRow LaneRowAt(const TConstArrayView<FRerouteLane> Lanes, const double Y, const FVector2D Span);

[[nodiscard]]
ELaneRow RowBesideBox(const double Y, const FBox2D& Box, const double Clearance);

[[nodiscard]]
ELaneRow RowBesideObstacles(const TMap<UEdGraphNode*, FBox2D>& Obstacles, const double Y, const FVector2D Span, const double Clearance);

enum class EPointInBoxes : uint8
{
	Outside,
	Inside,
};

[[nodiscard]]
EPointInBoxes PointInsideAnyBox(const FVector2D Point, const TConstArrayView<FBox2D> Boxes);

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
);

[[nodiscard]]
const FKnotNetBand* FindKnotNetBand(const TConstArrayView<FKnotNetBand> Bands, const TConstArrayView<const UEdGraphNode*> Ends);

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
bool IsSlicePrefix(const TConstArrayView<int32> Prefix, const TConstArrayView<int32> Key);

[[nodiscard]]
TArray<FBox2D> ForeignSliceBoxes(const FSliceBoxes* Slices, const TConstArrayView<const UEdGraphNode*> Ends);

[[nodiscard]]
FSliceBoxes MakeSliceBoxesAt(
	const TMap<const UEdGraphNode*, TArray<int32>>& Keys,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const TMap<UEdGraphNode*, FVector2D>& Sizes
);

[[nodiscard]]
FBox2D HomeSliceBox(const FSliceBoxes& Slices, const UEdGraphNode* First, const UEdGraphNode* Second);

[[nodiscard]]
EPolylineBoxContact SliceBoxesContact(
	const TConstArrayView<FVector2D> Logical, const TConstArrayView<FBox2D> Boxes, const EWireCheckShape Shape
);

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
bool LaneEndsWithCorner(TConstArrayView<FVector2D> Centres);

[[nodiscard]]
TArray<FVector2D> KeepLaneEnds(const TArray<FVector2D>& Centres);

static_assert(CrossProductMargin == ReadabilityEpsilon);

[[nodiscard]]
int32 CountPolylineCrossings(TConstArrayView<FVector2D> Path, TConstArrayView<TPair<FBox2D, TArray<FVector2D>>> Others);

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
int32 CountWiredPinsPassed(const UEdGraphPin* Pin, const ELaneSide Side);
}
}
