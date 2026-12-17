// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "K2/K2FormatSupport3.h"

namespace GraphFormatter::K2
{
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

namespace Detail
{
[[nodiscard]]
FString DescribeBoxHit(const TCHAR* ObstacleKind, const FBox2D& Obstacle, const TCHAR* CandidateKind, const FBox2D& Candidate);

[[nodiscard]]
FString DescribeFixedObstacleHit(const FBox2D& Obstacle, const FBox2D& CandidateNode);

[[nodiscard]]
FString DescribeComponentHit(const int32 Blocker, const FBox2D& Obstacle, const FBox2D& Candidate);

[[nodiscard]]
FComponentPlacement NextComponentPlacement(FComponentPlacement Placement, const FComponentPlacementCheck& Check, const double CellSize);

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
FString VersionedNodeKey(const UEdGraph& Graph, const UEdGraphNode& Node, const ERouteKeyVersion Version);

[[nodiscard]]
FString VersionedPinKey(const UEdGraphPin& Pin, const int32 PinIndex, const ERouteKeyVersion Version);

[[nodiscard]]
FString RouteEdgeKey(const UEdGraph& Graph, const TCHAR* Kind, const FRouteEndpoints& Ends, const ERouteKeyVersion Version);

[[nodiscard]]
UEdGraphPin* SoleLinkedPin(const UEdGraphPin* Pin);

[[nodiscard]]
UEdGraphPin* FindTapReader(const UEdGraph& Graph, UEdGraphPin& OutputPin, const UEdGraphPin& LastOutput, const FString& LogicalEdgeKey);

[[nodiscard]]
TValueOrError<FValidatedGeneratedRoute, FString> FindRouteKnots(UEdGraph& Graph, const FString& LogicalEdgeKey);

[[nodiscard]]
TValueOrError<FValidatedGeneratedRoute, FString> WithRouteEndpoints(
	const UEdGraph& Graph, FValidatedGeneratedRoute Route, const FString& LogicalEdgeKey
);

[[nodiscard]]
bool HasUsableEndpointNodes(const FRouteEndpoints& Ends);

[[nodiscard]]
bool HaveIndexedPinsOfOneKind(const FRouteEndpoints& Ends);

[[nodiscard]]
TValueOrError<FRouteEndpoints, FString> CheckedRouteEndpoints(const FValidatedGeneratedRoute& Route, const FString& LogicalEdgeKey);

[[nodiscard]]
TValueOrError<FString, FString> RouteIdentityKey(const UEdGraph& Graph, const FRouteEndpoints& Ends, const FString& LogicalEdgeKey);

[[nodiscard]]
TValueOrError<FAcceptedGeneratedRoute, FString> ValidateGeneratedRoute(UEdGraph& Graph, const FString& LogicalEdgeKey);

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
ELogicalPath CombineLogicalPaths(const ELogicalPath A, const ELogicalPath B);

void QueueGeneratedKnotReaders(const UEdGraphNode* Node, TArray<FPendingLogicalLink>& Pending);

[[nodiscard]]
TMap<UEdGraphPin*, ELogicalPath> ResolveLogicalInputs(const UEdGraphPin& OutputPin, const TSet<UEdGraphNode*>& GeneratedKnots);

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

void QueueUnvisitedKnot(UEdGraphNode* Knot, FKnotNetWalk& Walk);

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
FNodePinSummary SummarizePins(const UEdGraphNode& Node);

[[nodiscard]]
bool HasLinkedExecutionInput(const UEdGraphNode& Node);

[[nodiscard]]
bool IsInputOrOutputPin(const UEdGraphPin* Pin);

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
K2Layout::FPortSnapshot MakeLayoutPort(const FAdapterPinRecord& PinRecord, const UEdGraphPin& Pin);

inline constexpr int32 MaxExecKnotChainHops = 64;

struct FPinSpan
{
	double Right = TNumericLimits<double>::Lowest();
	double Top = TNumericLimits<double>::Max();
	double Bottom = TNumericLimits<double>::Lowest();
};

[[nodiscard]]
const UK2Node_Knot* NextKnotInChain(const UK2Node_Knot& Knot);

[[nodiscard]]
int32 KnotChainLength(const UEdGraphNode& First);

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
bool IsPlannableGeneratedTrunk(const FAdapterEdgeRecord& Edge);

enum class ERouteInstall : uint8
{
	Skipped,
	Installed,
};

[[nodiscard]]
TSet<const UEdGraphNode*> KnotsInGraph(const UEdGraph& Graph);

[[nodiscard]]
ERouteInstall RouteInstallOf(const FPlannedReroute& Route, const TSet<const UEdGraphNode*>& KnotsBeforeApply);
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
	FAdapterPinRecord MakePinRecord(
		const FAdapterNodeRecord& AdapterNode, const UEdGraphPin& Pin, const FPinOrder& Order, const UEdGraphPin* SpineOutput
	) const;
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
}
