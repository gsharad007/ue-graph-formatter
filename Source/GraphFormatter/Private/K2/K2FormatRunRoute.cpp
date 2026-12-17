// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatRun.h"

namespace GraphFormatter::K2
{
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
}
