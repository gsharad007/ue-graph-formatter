/*---------------------------------------------------------------------------------------------
 * Copyright (c) Howaajin. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h"

class UEdGraph;
class UEdGraphNode;
class UEdGraphPin;

namespace GraphFormatter::K2
{
inline constexpr double RerouteKnotWidth = 42.0;
inline constexpr double RerouteKnotHeight = 24.0;

enum class EKnotTangent : uint8
{
	Forward,
	Reversed
};

struct FWireEndTangents
{
	EKnotTangent Output = EKnotTangent::Forward;
	EKnotTangent Input = EKnotTangent::Forward;
};

enum class EWireCheckShape : uint8
{
	Spline,
	Straight
};

enum class ERoutesAvoidOtherBranchPaths : uint8
{
	Off,
	On,
	OnWithCellClearance,
};

enum class ESegmentBoxContact : uint8
{
	Apart,
	Touches,
};

enum class EBoxOverlap : uint8
{
	None,
	PositiveArea,
};

enum class EBroadPhase : uint8
{
	MayMeet,
	Apart,
};

struct FLogicalPinId
{
	const UEdGraphNode* Node = nullptr;
	FGuid PinId;

	[[nodiscard]]
	bool operator==(const FLogicalPinId& Other) const
	{ return Node == Other.Node && PinId == Other.PinId; }
};

struct FLogicalLink
{
	FLogicalPinId Output;
	FLogicalPinId Input;

	[[nodiscard]]
	bool operator==(const FLogicalLink& Other) const
	{ return Output == Other.Output && Input == Other.Input; }
};

enum class ELogicalLinkChange : uint8
{
	Same,
	Changed,
};

struct FRerouteSettings
{
	double ObstacleClearance = 48.0;
	double ChannelSpacing = 32.0;
	int32 MaxKnotsPerWire = 6;
	int32 LongDataWireRankThreshold = 3;
	int32 PlanningWorkBudget = 1000000;
	bool bRouteDataWires = true;
	bool bColumnReroutes = false;
	bool bReplaceExclusiveSourceLink = false;
	bool bAllowMergeInputs = false;
	bool bSkipFarSegmentPairs = false;
	bool bRetryObstructedSkipFar = false;
	bool bRetryBackwardOnly = false;
	bool bObstructionLikeScorecard = false;
	bool bNearMissNeedsFewerCrossings = false;
	ERoutesAvoidOtherBranchPaths AvoidOtherBranchPaths = ERoutesAvoidOtherBranchPaths::Off;
	bool bLaneIntervalColoring = false;
	bool bDropsClearEndpoints = false;
	bool bGutterCorridorRoutes = false;
	EWireCheckShape WireCheckShape = EWireCheckShape::Spline;
};

struct FRerouteEdge
{
	UEdGraphPin* OutputPin = nullptr;
	UEdGraphPin* InputPin = nullptr;
	FVector2D OutputAnchor = FVector2D::ZeroVector;
	FVector2D InputAnchor = FVector2D::ZeroVector;
	FString StableKey;
	TArray<FVector2D> PreferredWaypoints;
	bool bValidatePreferredWaypointsOnly = false;
	int32 RankSpan = 0;
	bool bExecution = false;
	FWireEndTangents Tangents;
	bool bExistingGeneratedRoute = false;
	bool bReservationOnly = false;
	TArray<FVector2D> ColumnSpans;
	TOptional<double> PreferredLaneY;
	TArray<double> GutterLanesY;
	TArray<double> OutputGutterLanesY;
	TArray<double> InputGutterLanesY;
	TArray<FBox2D> ForeignSliceBoxes;
	TArray<double> HomeSliceLanesY;
};

struct FRerouteObstacle
{
	UEdGraphNode* Node = nullptr;
	FBox2D Bounds = FBox2D(EForceInit::ForceInit);
};

struct FPlannedReroute
{
	FRerouteEdge Edge;
	TArray<FVector2D> Waypoints;
	TWeakObjectPtr<UEdGraphNode> OutputNode;
	TWeakObjectPtr<UEdGraphNode> InputNode;
	FGuid OutputPinId;
	FGuid InputPinId;
	FString TapOfKey;
	int32 TapKnotIndex = INDEX_NONE;
};

struct FReroutePlan
{
	TArray<FPlannedReroute> Routes;
	TArray<FString> RequiredRouteKeys;
	int32 SkippedWires = 0;
	bool bPlanningBudgetExhausted = false;
	bool bReplaceExclusiveSourceLink = false;
	bool bAllowMergeInputs = false;
	TArray<FString> Diagnostics;
};

struct FRerouteResult
{
	int32 RoutedWires = 0;
	int32 CreatedKnots = 0;
	int32 SkippedWires = 0;
	bool bTopologyRestorationFailed = false;
	bool bPlanningBudgetExhausted = false;
	TArray<FString> Diagnostics;

	bool WasModified() const { return CreatedKnots > 0; }
	bool HasFatalError() const { return bTopologyRestorationFailed; }
};

class FK2RerouteRouter
{
public:
	static TArray<FVector2D> BuildRenderedPolyline(TConstArrayView<FVector2D> LogicalPoints, FWireEndTangents Tangents = {});
	[[nodiscard]]
	static TArray<FVector2D> BuildCheckPolyline(
		TConstArrayView<FVector2D> LogicalPoints, EWireCheckShape Shape, FWireEndTangents Tangents = {}
	);
	static bool RenderedPolylinesIntersect(TConstArrayView<FVector2D> FirstPolyline, TConstArrayView<FVector2D> SecondPolyline);
	static bool RenderedPolylinesIntersectExceptAtSharedTerminals(
		TConstArrayView<FVector2D> FirstPolyline,
		TConstArrayView<FVector2D> SecondPolyline,
		TConstArrayView<FVector2D> IgnoredSharedTerminals
	);

	[[nodiscard]]
	static ESegmentBoxContact SegmentTouchesClosedBox(const FVector2D& Start, const FVector2D& End, const FBox2D& Box);
	[[nodiscard]]
	static EBoxOverlap KnotBoxesOverlap(const FBox2D& First, const FBox2D& Second);
	[[nodiscard]]
	static double Cross(const FVector2D& Left, const FVector2D& Right);
	[[nodiscard]]
	static EBroadPhase SegmentsBroadPhase(
		const FVector2D& FirstStart, const FVector2D& FirstEnd, const FVector2D& SecondStart, const FVector2D& SecondEnd, double Margin
	);
	[[nodiscard]]
	static EBroadPhase SegmentBoxBroadPhase(const FVector2D& Start, const FVector2D& End, const FBox2D& Box, double Margin);

	[[nodiscard]]
	static TArray<FLogicalLink> CollectLogicalLinks(TConstArrayView<const UEdGraphPin*> Pins);
	[[nodiscard]]
	static ELogicalLinkChange CompareLogicalLinks(TConstArrayView<FLogicalLink> Before, TConstArrayView<FLogicalLink> After);

	static bool IsGeneratedRerouteNode(const UEdGraphNode* Node);
	[[nodiscard]]
	static TOptional<FString> GeneratedRouteKeyOf(const UEdGraphNode* Node);
	static TArray<FString> GetGeneratedTapKeys(const UEdGraphNode* Node);

	struct FGeneratedRoute
	{
		TArray<UEdGraphNode*> Knots;
		TArray<FVector2D> Waypoints;
	};
	[[nodiscard]]
	static TOptional<FGeneratedRoute> FindGeneratedRoute(UEdGraph& Graph, FStringView LogicalEdgeKey);

	static FReroutePlan Plan(
		TConstArrayView<FRerouteEdge> Edges,
		TConstArrayView<FRerouteObstacle> Obstacles,
		const TSet<UEdGraphNode*>& Scope,
		const FRerouteSettings& Settings,
		double GridSize
	);

	static FRerouteResult ApplyPlan(UEdGraph& Graph, const FReroutePlan& Plan);

	static FRerouteResult Route(
		UEdGraph& Graph,
		TConstArrayView<FRerouteEdge> Edges,
		TConstArrayView<FRerouteObstacle> Obstacles,
		const TSet<UEdGraphNode*>& Scope,
		const FRerouteSettings& Settings,
		double GridSize
	);
};
} // namespace GraphFormatter::K2
