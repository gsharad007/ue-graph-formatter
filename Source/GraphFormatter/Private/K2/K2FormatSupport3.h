// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "K2/K2FormatSupport2.h"

namespace GraphFormatter::K2
{
namespace Detail
{

inline constexpr int32 MaxFallbackDiagnostics = 8;
inline constexpr int32 MaxListedRerouteRejections = 4;
inline constexpr int32 MaxImprovingRightSideRejectionDiagnostics = 4;
inline constexpr int32 MaxRerouteReconciliationPasses = 4;

[[nodiscard]]
EFallbackMove AnyMoved(const EFallbackMove First, const EFallbackMove Second);

struct FGroupMoveText
{
	const TCHAR* CoherentMove = TEXT("");
	const TCHAR* MemberMove = TEXT("");
	const TCHAR* BroadMove = TEXT("");
};

inline constexpr FGroupMoveText RefinementText{
	TEXT("refinement"),
	TEXT("moving its preferred layout group"),
	TEXT("horizontal spacing refinement"),
};

inline constexpr FGroupMoveText RightSideShiftText{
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
bool IsPreferredExecutionEdge(const FAdapterEdgeRecord& Edge);

[[nodiscard]]
bool HasAnyExecutionPin(const UEdGraphNode& Node);

[[nodiscard]]
bool IsOneCellForwardStep(const FVector2D& Delta, const double CellSize);

[[nodiscard]]
double ExecutionColumnRight(
	const TConstArrayView<FAdapterNodeRecord> AuthoredNodes,
	const FLayeredPositions& Positions,
	const FVector2D& SourcePosition,
	const double SourceWidth
);

[[nodiscard]]
double RequiredExecutionTargetX(
	const FReadabilityEvaluationContext& Context, const FAdapterEdgeRecord& Edge, const FVector2D& SourcePosition, const double ColumnRight
);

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
);

[[nodiscard]]
TOptional<FNodePairGap> GapToWiden(const FHorizontalPair& Pair, const double CellSize);

[[nodiscard]]
FConservativeFallbackResult BuildConservativeFallback(
	const FReadabilityEvaluationContext& ReadabilityContext,
	TConstArrayView<FAdapterEdgeRecord> LayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions,
	const TSet<const UEdGraphNode*>& LockedNodes,
	FFindGlobalRegression FindGlobalRegression
);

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

[[nodiscard]]
FConservativeFallbackResult BuildConvergedConservativeFallback(
	const FReadabilityEvaluationContext& OriginalContext,
	TConstArrayView<FAdapterEdgeRecord> LayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions,
	FRebuildPreferredPositions RebuildPreferredPositions,
	FFindAdditionalRegression FindAdditionalRegression
);

[[nodiscard]]
FBox2D ResolveCurrentNodeBounds(const UEdGraphNode& Node, const FGraphGeometrySnapshot& Geometry);

inline const TCHAR* const CommentNonMembersMetadataKey = TEXT("GraphFormatter.CommentNonMembers");
inline const TCHAR* const CommentSplitOfMetadataKey = TEXT("GraphFormatter.CommentSplitOf");

[[nodiscard]]
FString ResolveCommentGroupKey(const UEdGraphNode_Comment& Comment, const TSet<FString>& CommentGuids);

[[nodiscard]]
bool IsOriginalCommentMember(
	const UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry, const UEdGraphNode_Comment& Comment, const UEdGraphNode& Candidate
);

[[nodiscard]]
bool ArePinsReciprocallyLinked(const UEdGraphPin* First, const UEdGraphPin* Second);

[[nodiscard]]
bool IsWellLinkedKnot(const UK2Node_Knot* Knot, const UEdGraphPin* PreviousOutput, const TOptional<int32> ExpectedPreviousLinks);

[[nodiscard]]
bool IsExecMergeInput(const UEdGraphPin& Pin);

[[nodiscard]]
bool IsWellLinkedRouteEnd(const UEdGraphPin& LastOutput, const UEdGraphPin& InputPin, const int32 ExpectedLinks);

[[nodiscard]]
bool IsGeneratedRouteTopologyValid(const FAdapterEdgeRecord& Edge, TConstArrayView<UEdGraphNode*> OrderedKnots);

[[nodiscard]]
FBox2D InflateBox(const FBox2D& Bounds, const double Amount);

[[nodiscard]]
FBox2D SnapBoxToGrid(FBox2D Box, const double GridSize);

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

[[nodiscard]]
double SnapUp(const double Value, const double GridSize);

[[nodiscard]]
K2Layout::EBranchSlicePacking ToBranchSlicePacking(const EGraphBranchPathPacking Packing);

[[nodiscard]]
double ResolveLayoutCellSize(const UFormatterSettings& Settings, const double FineGridSize);

[[nodiscard]]
bool SelectionMatches(const SGraphEditor& GraphEditor, const TSet<UEdGraphNode*>& ExpectedSelection);

void RestoreSelection(SGraphEditor& GraphEditor, const TSet<UEdGraphNode*>& ExpectedSelection);
}

using namespace Detail;
}
