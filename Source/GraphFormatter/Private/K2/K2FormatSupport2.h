// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "K2/K2FormatSupport1.h"

namespace GraphFormatter::K2
{
namespace Detail
{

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

[[nodiscard]]
FLanePlan PlanRerouteLane(
	const FLaneRequest& Request,
	const TMap<UEdGraphNode*, FBox2D>& Obstacles,
	TArray<FRerouteLane>& Lanes,
	const FLanePlanOptions& Options
);

[[nodiscard]]
TPair<FBox2D, TArray<FVector2D>> MakeCheckedWire(TArray<FVector2D> Drawn);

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

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredLaneChains(
	const FAuthoredLaneChainInputs& Inputs, const FAuthoredLaneChainOutputs& Outputs
);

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

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> BuildAuthoredRerouteColumnAlignments(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
);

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

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredKnotNets(const FAuthoredKnotNetInputs& Inputs, TArray<FRerouteLane>& Lanes);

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
}
}
