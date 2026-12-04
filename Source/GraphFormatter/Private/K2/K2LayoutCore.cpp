/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2LayoutCore.h"

#include "Algo/Sort.h"
#include "Containers/BitArray.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/Function.h"

namespace GraphFormatter::K2Layout
{
bool FLayoutPlan::HasErrors() const noexcept
{
	for (const FLayoutDiagnostic& Diagnostic : Diagnostics)
	{
		if (Diagnostic.Severity == EDiagnosticSeverity::Error) { return true; }
	}
	return false;
}

namespace Private
{
[[nodiscard]]
bool StableLess(const FString& A, const FString& B)
{ return A.Compare(B, ESearchCase::CaseSensitive) < 0; }

[[nodiscard]]
bool StableEqual(const FString& A, const FString& B)
{ return A.Equals(B, ESearchCase::CaseSensitive); }

[[nodiscard]]
double SnapNearest(const double Value, const double Grid)
{ return Grid > 0.0 ? FMath::RoundToDouble(Value / Grid) * Grid : Value; }

[[nodiscard]]
double SnapUp(const double Value, const double Grid)
{ return Grid > 0.0 ? FMath::CeilToDouble(Value / Grid) * Grid : Value; }

[[nodiscard]]
double SnapDown(const double Value, const double Grid)
{ return Grid > 0.0 ? FMath::FloorToDouble(Value / Grid) * Grid : Value; }

/** Lexicographic order where a prefix sorts before its extensions. */
[[nodiscard]]
bool SliceKeyLess(const TArray<int32>& A, const TArray<int32>& B)
{
	const int32 Shared = FMath::Min(A.Num(), B.Num());
	for (int32 Index = 0; Index < Shared; ++Index)
	{
		if (A[Index] != B[Index]) { return A[Index] < B[Index]; }
	}
	return A.Num() < B.Num();
}

[[nodiscard]]
FString SliceKeyString(const TArray<int32>& Key)
{
	FString Text;
	for (const int32 Part : Key)
	{
		Text += FString::Printf(TEXT("%d."), Part);
	}
	return Text;
}

[[nodiscard]]
bool SliceKeyHasPrefix(const TArray<int32>& Key, const TArray<int32>& Prefix)
{
	if (Key.Num() < Prefix.Num()) { return false; }
	for (int32 Index = 0; Index < Prefix.Num(); ++Index)
	{
		if (Key[Index] != Prefix[Index]) { return false; }
	}
	return true;
}

/** True when a wire from SourceKey enters an arm containing Key from outside that arm and its ancestors. */
[[nodiscard]]
bool EntersArmFromOutside(const TArray<int32>& Key, const TArray<int32>& SourceKey)
{
	for (int32 Depth = 1; Depth < Key.Num(); ++Depth)
	{
		if (Key[Depth] == 0) { continue; }
		const TArray<int32> Arm(Key.GetData(), Depth + 1);
		if (!SliceKeyHasPrefix(SourceKey, Arm) && !SliceKeyHasPrefix(Arm, SourceKey)) { return true; }
	}
	return false;
}

[[nodiscard]]
double Median(TArray<double> Values)
{
	if (Values.IsEmpty()) { return 0.0; }
	Values.Sort();
	const int32 Middle = Values.Num() / 2;
	return Values.Num() % 2 == 0 ? (Values[Middle - 1] + Values[Middle]) * 0.5 : Values[Middle];
}

struct FPortState
{
	FPortSnapshot Snapshot;
};

struct FNodeState
{
	FNodeSnapshot Snapshot;
	TArray<FPortState> Ports;
	TMap<FPortKey, int32> PortByKey;
	TArray<int32> ExecutionIn;
	TArray<int32> ExecutionOut;
	TArray<int32> DataIn;
	TArray<int32> DataOut;
	FVector2D Position{ FVector2D::ZeroVector };
	int32 Component{ INDEX_NONE };
	int32 Scc{ INDEX_NONE };
	int32 Rank{ INDEX_NONE };
	int32 Order{ INDEX_NONE };
	int32 Vertex{ INDEX_NONE };
	/** The consumer a pure provider was placed against; providers move with their consumer's slice. */
	int32 ProviderAnchor{ INDEX_NONE };
	/** R6: the consumer this input stacks against, its stacked inputs in pin order, and their block. */
	int32 StackOwner{ INDEX_NONE };
	TArray<int32> StackChildren;
	/** Top-left relative to StackOwner's top-left. */
	FVector2D StackOffset{ FVector2D::ZeroVector };
	/** This node plus everything stacked above (Target inputs) and below it. */
	FVector2D StackBlock{ FVector2D::ZeroVector };
	/** Distance from the top of StackBlock down to this node's top. */
	double StackAbove{ 0.0 };
	/** How far StackBlock reaches left of this node's left edge (inputs that grow left). */
	double StackLeft{ 0.0 };
	/** Branch-slice path from the subsection root: one child index per branching ancestor. */
	TArray<int32> SliceKey;
	bool bPlaced{ false };
};

struct FExecutionEdgeState
{
	FExecutionEdgeSnapshot Snapshot;
	int32 SourceNode{ INDEX_NONE };
	int32 SourcePort{ INDEX_NONE };
	int32 TargetNode{ INDEX_NONE };
	int32 TargetPort{ INDEX_NONE };
	int32 EffectiveBranchOrder{ 0 };
	TArray<int32> Chain;
};

struct FDataEdgeState
{
	FDataEdgeSnapshot Snapshot;
	int32 SourceNode{ INDEX_NONE };
	int32 SourcePort{ INDEX_NONE };
	int32 TargetNode{ INDEX_NONE };
	int32 TargetPort{ INDEX_NONE };
};

struct FSccState
{
	FString StableKey;
	TArray<int32> Nodes;
	TArray<int32> Out;
	int32 Component{ INDEX_NONE };
	int32 Rank{ 0 };
	int32 InDegree{ 0 };
};

struct FVertexState
{
	FString StableKey;
	FVector2D Size{ FVector2D::ZeroVector };
	FVector2D Position{ FVector2D::ZeroVector };
	TArray<int32> InSegments;
	TArray<int32> OutSegments;
	int32 Node{ INDEX_NONE };
	int32 Component{ INDEX_NONE };
	int32 Rank{ INDEX_NONE };
	int32 Order{ INDEX_NONE };
	int32 AlignmentBlock{ INDEX_NONE };
	double RelativeY{ 0.0 };
	/** Extent above the node's top reserved for stacked Target inputs; Size.Y is measured from the top. */
	double Above{ 0.0 };
	FVector2D OriginalPosition{ FVector2D::ZeroVector };
	bool bVirtual{ false };
	bool bHasOriginalPosition{ false };
};

struct FSegmentState
{
	int32 ExecutionEdge{ INDEX_NONE };
	int32 SourceVertex{ INDEX_NONE };
	int32 TargetVertex{ INDEX_NONE };
	double SourcePortY{ 0.0 };
	double TargetPortY{ 0.0 };
	int32 SourcePortOrder{ 0 };
	int32 TargetPortOrder{ 0 };
};

struct FOrderConstraint
{
	int32 Before{ INDEX_NONE };
	int32 After{ INDEX_NONE };
	FString SubjectKey;
};

struct FNeighbourMetric
{
	double Barycenter{ 0.0 };
	double Median{ 0.0 };
	int32 PreviousOrder{ INDEX_NONE };
	bool bConnected{ false };
};

struct FAlignmentBlock
{
	FString StableKey;
	TArray<int32> Vertices;
	double DesiredOrder{ 0.0 };
	double BaseY{ 0.0 };
	int32 GlobalOrder{ INDEX_NONE };
};

struct FComponentState
{
	FString StableKey;
	TArray<int32> Nodes;
	TArray<int32> Vertices;
	TArray<TArray<int32>> Layers;
	FVector2D PackedOffset{ FVector2D::ZeroVector };
	int32 AnchorNode{ INDEX_NONE };
	FVector2D AuthoredAnchor{ FVector2D::ZeroVector };
	bool bHasAuthoredAnchor{ false };
	TArray<int32> Roots;
	int32 LifecyclePriority{ EntryPointPriority::Event };
};

enum class EProviderSide : uint8
{
	Above,
	Below,
};

struct FRect
{
	double Left{ 0.0 };
	double Top{ 0.0 };
	double Right{ 0.0 };
	double Bottom{ 0.0 };
};

class FLayoutBuilder
{
public:
	FLayoutBuilder(const FGraphSnapshot& InSnapshot, const FLayoutSettings& InSettings)
		: Snapshot(InSnapshot)
		, Settings(InSettings)
	{
	}

	[[nodiscard]]
	FLayoutPlan Build();

private:
	void SanitizeSettings();
	void BuildNodes();
	void BuildEdges();
	void BuildComponents();
	void BuildExecutionSubsectionComponents();
	void BuildExecutionSccs();
	void RankExecutionSccs();
	void RankLoopBodies();
	void BuildExecutionVertices();
	void BuildBranchConstraints();
	void OrderExecutionLayers();
	void BuildInputStacks();
	void PlaceExecutionLayers();
	void PlacePureDataNodes();
	void PlaceStackedInputs();
	void PlaceDataNodesAndSlices();
	void BuildSliceKeys();
	void SeparateBranchSlices();
	[[nodiscard]]
	TMap<int32, int32> BuildSliceJoins(const FComponentState& Component) const;
	[[nodiscard]]
	bool IsSliceAbove(const TArray<int32>& Key) const;
	[[nodiscard]]
	int32 OuterSliceSide(const TArray<int32>& Key, int32 FromDepth) const;
	void BuildJoinLaneConstraints();
	void TuckCommentDataIslands();
	void PackComponents();
	void ShiftSubsectionsForDataFlow();
	void BuildResult();

	void AddDiagnostic(EDiagnosticSeverity Severity, EDiagnosticCode Code, const FString& Subject, FString Message);
	void BuildPorts(FNodeState& Node, const FNodeSnapshot& SourceNode);
	void BuildExecutionEdges(const TMap<FEdgeKey, int32>& EdgeKeyCounts);
	void BuildDataEdges(const TMap<FEdgeKey, int32>& EdgeKeyCounts);
	[[nodiscard]]
	bool ResolveEndpoint(
		const FPortReference& Reference, EPortDirection Direction, EPortKind Kind, int32& OutNode, int32& OutPort, const FString& EdgeKey
	);
	void SortIncidentEdges();
	void VisitTarjan(
		int32 NodeIndex,
		int32& NextIndex,
		TArray<int32>& Indices,
		TArray<int32>& LowLinks,
		TArray<int32>& Stack,
		TBitArray<>& OnStack,
		TArray<TArray<int32>>& FoundSccs
	);
	void NormalizeSccs(TArray<TArray<int32>> FoundSccs);
	void BuildComponentLayers(FComponentState& Component);
	void ApplyOrderingSweep(FComponentState& Component, bool bDownward, bool bMedianFirst);
	void SortLayerByNeighbours(TArray<int32>& Layer, bool bUseIncoming, bool bMedianFirst);
	void ApplyHardOrder(TArray<int32>& Layer);
	void ImproveByAdjacentSwaps(FComponentState& Component, bool bReverse, int32& RemainingEvaluationBudget);
	[[nodiscard]]
	bool LayerHonorsHardOrder(const TArray<int32>& Layer) const;
	[[nodiscard]]
	int64 CountCrossings(const FComponentState& Component) const;
	[[nodiscard]]
	int64 CountCrossingsBetweenRanks(const FComponentState& Component, int32 LowerRank) const;
	void SelectAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& OutBlocks);
	void OrderAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks);
	void PositionAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks);
	void PositionRankColumns(FComponentState& Component);
	[[nodiscard]]
	double MeasurePureInputCorridor(int32 NodeIndex, TSet<int32>& Visiting) const;
	void PlacePureWave(FComponentState& Component, TArray<int32>& RemainingPureNodes);
	void PlaceDataOnlyAnchors(FComponentState& Component, TArray<int32>& RemainingPureNodes);
	void PlacePureNode(
		int32 NodeIndex,
		const TArray<int32>& PlacedTargets,
		int32 PrimaryTarget,
		EProviderSide ProviderSide,
		double ProviderColumnWidth,
		TArray<FRect>& Obstacles
	);
	[[nodiscard]]
	double FindCollisionFreeY(const FNodeState& Node, double X, double DesiredY, const TArray<FRect>& Obstacles) const;
	[[nodiscard]]
	double FindCollisionFreeY(const FVector2D& Size, double X, double DesiredY, const TArray<FRect>& Obstacles) const;
	[[nodiscard]]
	double FindCollisionFreeProviderY(
		const FNodeState& Node, double X, double DesiredY, EProviderSide ProviderSide, const TArray<FRect>& Obstacles
	) const;
	[[nodiscard]]
	FVector2D LayoutStackNaturally(int32 NodeIndex);
	[[nodiscard]]
	bool FeedsSelfTarget(int32 Source, int32 Target) const;
	[[nodiscard]]
	bool StacksAbove(int32 NodeIndex) const;
	[[nodiscard]]
	FVector2D PackStackChildren(int32 NodeIndex, double RowWidth);
	[[nodiscard]]
	bool GrowsInputsLeft(int32 NodeIndex) const;
	[[nodiscard]]
	FVector2D PackStackChildrenLeft(int32 NodeIndex);
	void PlaceStackChildren(int32 NodeIndex);
	[[nodiscard]]
	bool UsesInputStacks() const;
	[[nodiscard]]
	double StackMicrogrid() const;
	[[nodiscard]]
	TArray<int32> ForwardExecutionChildren(int32 NodeIndex) const;
	[[nodiscard]]
	int32 ResolveSliceOwner(int32 NodeIndex) const;
	[[nodiscard]]
	FRect CalculateComponentBounds(const FComponentState& Component) const;
	void OffsetComponent(FComponentState& Component, const FVector2D& Offset);

	[[nodiscard]]
	bool IsExecutionParticipant(const FNodeState& Node) const;
	[[nodiscard]]
	const FPortState& GetPort(int32 NodeIndex, int32 PortIndex) const;
	[[nodiscard]]
	int32 FirstDownstreamVertex(const FExecutionEdgeState& Edge) const;
	[[nodiscard]]
	bool IsGridEnabled() const;
	[[nodiscard]]
	bool IsHybridGrid() const;
	[[nodiscard]]
	bool IsPreserveMode() const;
	[[nodiscard]]
	bool UsesDocumentRule(bool bRule) const;
	[[nodiscard]]
	bool UsesBranchSlices() const;
	[[nodiscard]]
	bool AuthoredNodeLess(int32 A, int32 B) const;
	[[nodiscard]]
	bool AuthoredVertexLess(int32 A, int32 B) const;
	/** Preserve: authored order. Reflow: stable key only, so authored positions never decide. */
	[[nodiscard]]
	bool ReadingNodeLess(int32 A, int32 B) const;
	/** Subsection roots: lifecycle band, then Preserve authored order or Reflow entry name and key. */
	[[nodiscard]]
	bool RootLess(int32 A, int32 B) const;
	void ResolveComponentRoots(FComponentState& Component);
	[[nodiscard]]
	bool ComponentReadingLess(const FComponentState& Left, const FComponentState& Right) const;
	[[nodiscard]]
	TArray<int32> OrderComponentsForReading() const;
	/** Settings.ReadersFollowProviders applied to a reading order. */
	[[nodiscard]]
	TArray<int32> OrderReadersAfterProviders(TConstArrayView<int32> Order) const;
	[[nodiscard]]
	TArray<int32> OrderBoundEventsAfterBinder(TConstArrayView<int32> Order) const;
	[[nodiscard]]
	bool IsBoundEventEdge(const FDataEdgeState& Edge) const;
	void AttachProvidersToEarliestReader(TConstArrayView<int32> NodeOrder);
	[[nodiscard]]
	double LayoutCell() const;
	[[nodiscard]]
	double GridX() const;
	[[nodiscard]]
	double GridY() const;

	const FGraphSnapshot& Snapshot;
	FLayoutSettings Settings;
	FLayoutPlan Plan;
	TArray<FNodeState> Nodes;
	TArray<FExecutionEdgeState> ExecutionEdges;
	TArray<FDataEdgeState> DataEdges;
	TArray<FSccState> Sccs;
	TArray<FVertexState> Vertices;
	TArray<FSegmentState> Segments;
	TArray<FOrderConstraint> BranchConstraints;
	/** Order-only constraints from BuildJoinLaneConstraints: no branch spacing is added for them. */
	TArray<FOrderConstraint> JoinLaneConstraints;
	/** Join nodes whose incoming wires are not kept straight (bJoinLanesTowardSpine). */
	TSet<int32> JoinLaneHeads;
	/** Per branching slice key: how many child slots (1..N, after the spine's slot 0) draw above the line. */
	TMap<FString, int32> AboveSliceCounts;
	TArray<FComponentState> Components;
	TMap<FNodeKey, int32> NodeByKey;
	TSet<FEdgeKey> ReportedDuplicateEdgeKeys;
	bool bReportedContradictoryBranchOrder{ false };
	bool bHasAuthoredLayout{ false };
};

void FLayoutBuilder::AddDiagnostic(
	const EDiagnosticSeverity Severity, const EDiagnosticCode Code, const FString& Subject, FString Message
)
{ Plan.Diagnostics.Add(FLayoutDiagnostic{ Severity, Code, Subject, MoveTemp(Message) }); }

void FLayoutBuilder::SanitizeSettings()
{
	const auto NonNegativeFinite = [](const double Value)
	{ return FMath::IsFinite(Value) ? FMath::Max(0.0, Value) : 0.0; };
	Settings.HorizontalSpacing = NonNegativeFinite(Settings.HorizontalSpacing);
	Settings.VerticalSpacing = NonNegativeFinite(Settings.VerticalSpacing);
	Settings.BranchSpacing = NonNegativeFinite(Settings.BranchSpacing);
	Settings.PureNodeHorizontalSpacing = NonNegativeFinite(Settings.PureNodeHorizontalSpacing);
	Settings.PureNodeVerticalSpacing = NonNegativeFinite(Settings.PureNodeVerticalSpacing);
	Settings.CollisionClearance = NonNegativeFinite(Settings.CollisionClearance);
	Settings.ComponentSpacing.X = NonNegativeFinite(Settings.ComponentSpacing.X);
	Settings.ComponentSpacing.Y = NonNegativeFinite(Settings.ComponentSpacing.Y);
	Settings.ComponentRowWidth = NonNegativeFinite(Settings.ComponentRowWidth);
	Settings.GridSize.X = NonNegativeFinite(Settings.GridSize.X);
	Settings.GridSize.Y = NonNegativeFinite(Settings.GridSize.Y);
	Settings.LayoutCellSize = NonNegativeFinite(Settings.LayoutCellSize);
	Settings.OrderingSweeps = FMath::Clamp(Settings.OrderingSweeps, 0, 64);
	Settings.AdjacentSwapPasses = FMath::Clamp(Settings.AdjacentSwapPasses, 0, 32);
	Settings.AdjacentSwapEvaluationBudget = FMath::Clamp(Settings.AdjacentSwapEvaluationBudget, 0, 100000);
	Settings.BranchSliceGapCells = FMath::Clamp(Settings.BranchSliceGapCells, 0, 64);
	Settings.CommentPadding = FMath::Clamp(Settings.CommentPadding, 0.0, 4096.0);
}

bool FLayoutBuilder::IsGridEnabled() const { return Settings.GridPolicy != EGridPolicy::None; }

bool FLayoutBuilder::IsHybridGrid() const { return Settings.GridPolicy == EGridPolicy::HybridExecution; }

bool FLayoutBuilder::IsPreserveMode() const
{ return Settings.LayoutMode == ELayoutMode::PreserveAuthored && bHasAuthoredLayout; }

bool FLayoutBuilder::UsesDocumentRule(const bool bRule) const { return bRule && !IsPreserveMode(); }

bool FLayoutBuilder::UsesBranchSlices() const { return UsesDocumentRule(Settings.BranchSliceGapCells > 0); }

bool FLayoutBuilder::UsesInputStacks() const { return UsesDocumentRule(Settings.bStackInputsFromConsumerTop); }

double FLayoutBuilder::StackMicrogrid() const { return FMath::Max(1.0, Settings.GridSize.X); }

double FLayoutBuilder::LayoutCell() const { return Settings.LayoutCellSize; }

double FLayoutBuilder::GridX() const { return IsGridEnabled() ? Settings.GridSize.X : 0.0; }

double FLayoutBuilder::GridY() const { return IsGridEnabled() ? Settings.GridSize.Y : 0.0; }

bool FLayoutBuilder::AuthoredNodeLess(const int32 A, const int32 B) const
{
	const FNodeSnapshot& Left = Nodes[A].Snapshot;
	const FNodeSnapshot& Right = Nodes[B].Snapshot;
	if (Left.bHasOriginalPosition != Right.bHasOriginalPosition) { return Left.bHasOriginalPosition; }
	if (Left.bHasOriginalPosition)
	{
		if (Left.OriginalPosition.Y != Right.OriginalPosition.Y)
		{
			return Left.OriginalPosition.Y < Right.OriginalPosition.Y;
		}
		if (Left.OriginalPosition.X != Right.OriginalPosition.X)
		{
			return Left.OriginalPosition.X < Right.OriginalPosition.X;
		}
	}
	return StableLess(Left.Key.Value, Right.Key.Value);
}

bool FLayoutBuilder::AuthoredVertexLess(const int32 A, const int32 B) const
{
	const FVertexState& Left = Vertices[A];
	const FVertexState& Right = Vertices[B];
	if (Left.bHasOriginalPosition != Right.bHasOriginalPosition) { return Left.bHasOriginalPosition; }
	if (Left.bHasOriginalPosition)
	{
		if (Left.OriginalPosition.Y != Right.OriginalPosition.Y)
		{
			return Left.OriginalPosition.Y < Right.OriginalPosition.Y;
		}
		if (Left.OriginalPosition.X != Right.OriginalPosition.X)
		{
			return Left.OriginalPosition.X < Right.OriginalPosition.X;
		}
	}
	return StableLess(Left.StableKey, Right.StableKey);
}

bool FLayoutBuilder::ReadingNodeLess(const int32 A, const int32 B) const
{
	if (IsPreserveMode()) { return AuthoredNodeLess(A, B); }
	return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value);
}

bool FLayoutBuilder::RootLess(const int32 A, const int32 B) const
{
	const FNodeSnapshot& Left = Nodes[A].Snapshot;
	const FNodeSnapshot& Right = Nodes[B].Snapshot;
	if (UsesDocumentRule(Settings.bOrderSubsectionsByLifecycle) && Left.SubsectionPriority != Right.SubsectionPriority)
	{
		return Left.SubsectionPriority < Right.SubsectionPriority;
	}
	if (IsPreserveMode()) { return AuthoredNodeLess(A, B); }
	const int32 NameOrder = Left.EntryName.Compare(Right.EntryName, ESearchCase::IgnoreCase);
	if (NameOrder != 0) { return NameOrder < 0; }
	return StableLess(Left.Key.Value, Right.Key.Value);
}

void FLayoutBuilder::ResolveComponentRoots(FComponentState& Component)
{
	TArray<int32> Roots;
	for (const int32 NodeIndex : Component.Nodes)
	{
		if (!IsExecutionParticipant(Nodes[NodeIndex])) { continue; }
		bool bHasComponentInput = false;
		for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionIn)
		{
			bHasComponentInput |= Nodes[ExecutionEdges[EdgeIndex].SourceNode].Component == Nodes[NodeIndex].Component;
		}
		if (!bHasComponentInput) { Roots.Add(NodeIndex); }
	}
	// Reflow: where the paths of several roots meet, the root entering the shared node through the
	// earlier input pin reads first, so the join keeps that wire straight. Authored order is never
	// consulted, and ordering between subsections (RootLess on anchors) does not use this.
	TMap<int32, int32> JoinEntryOrder;
	if (!IsPreserveMode() && Roots.Num() > 1)
	{
		TArray<TMap<int32, int32>> EntryPorts;
		EntryPorts.SetNum(Roots.Num());
		for (int32 RootIndex = 0; RootIndex < Roots.Num(); ++RootIndex)
		{
			TMap<int32, int32>& Entry = EntryPorts[RootIndex];
			TArray<int32> Queue{ Roots[RootIndex] };
			TSet<int32> Reached{ Roots[RootIndex] };
			for (int32 Head = 0; Head < Queue.Num(); ++Head)
			{
				for (const int32 EdgeIndex : Nodes[Queue[Head]].ExecutionOut)
				{
					const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
					if (Nodes[Edge.TargetNode].Component != Nodes[Queue[Head]].Component) { continue; }
					const int32 PortOrder = GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.SemanticOrder;
					int32& Best = Entry.FindOrAdd(Edge.TargetNode, MAX_int32);
					Best = FMath::Min(Best, PortOrder);
					if (!Reached.Contains(Edge.TargetNode))
					{
						Reached.Add(Edge.TargetNode);
						Queue.Add(Edge.TargetNode);
					}
				}
			}
		}
		// Only a shared node entered through different pins says which path is primary.
		TMap<int32, TSet<int32>> PortsByNode;
		for (const TMap<int32, int32>& Entry : EntryPorts)
		{
			for (const TPair<int32, int32>& Port : Entry)
			{
				PortsByNode.FindOrAdd(Port.Key).Add(Port.Value);
			}
		}
		for (int32 RootIndex = 0; RootIndex < Roots.Num(); ++RootIndex)
		{
			int32 Order = MAX_int32;
			for (const TPair<int32, int32>& Entry : EntryPorts[RootIndex])
			{
				if (PortsByNode.FindChecked(Entry.Key).Num() > 1) { Order = FMath::Min(Order, Entry.Value); }
			}
			JoinEntryOrder.Add(Roots[RootIndex], Order);
		}
	}
	Roots.Sort(
		[this, &JoinEntryOrder](const int32 A, const int32 B)
		{
			const FNodeSnapshot& Left = Nodes[A].Snapshot;
			const FNodeSnapshot& Right = Nodes[B].Snapshot;
			if (UsesDocumentRule(Settings.bOrderSubsectionsByLifecycle)
				&& Left.SubsectionPriority != Right.SubsectionPriority)
			{
				return Left.SubsectionPriority < Right.SubsectionPriority;
			}
			const int32 LeftJoin = JoinEntryOrder.FindRef(A);
			const int32 RightJoin = JoinEntryOrder.FindRef(B);
			if (LeftJoin != RightJoin) { return LeftJoin < RightJoin; }
			return RootLess(A, B);
		}
	);
	Component.Roots = Roots;
	if (!Roots.IsEmpty())
	{
		Component.AnchorNode = Roots[0];
		Component.LifecyclePriority = Nodes[Roots[0]].Snapshot.SubsectionPriority;
		return;
	}
	Component.AnchorNode = Component.Nodes[0];
	for (const int32 NodeIndex : Component.Nodes)
	{
		if (IsExecutionParticipant(Nodes[NodeIndex]))
		{
			Component.AnchorNode = NodeIndex;
			break;
		}
	}
}

bool FLayoutBuilder::ComponentReadingLess(const FComponentState& Left, const FComponentState& Right) const
{
	const auto HasExecutionParticipant = [this](const FComponentState& Component)
	{
		return Component.Nodes.ContainsByPredicate([this](const int32 NodeIndex)
												   { return IsExecutionParticipant(Nodes[NodeIndex]); });
	};
	const bool bLeftHasExecution = HasExecutionParticipant(Left);
	const bool bRightHasExecution = HasExecutionParticipant(Right);
	if (bLeftHasExecution != bRightHasExecution) { return bLeftHasExecution; }
	if (Settings.bOrderSubsectionsByLifecycle && Left.LifecyclePriority != Right.LifecyclePriority)
	{
		return Left.LifecyclePriority < Right.LifecyclePriority;
	}
	if (Left.AnchorNode != INDEX_NONE && Right.AnchorNode != INDEX_NONE && Left.AnchorNode != Right.AnchorNode)
	{
		return RootLess(Left.AnchorNode, Right.AnchorNode);
	}
	return StableLess(Left.StableKey, Right.StableKey);
}

TArray<int32> FLayoutBuilder::OrderComponentsForReading() const
{
	TArray<int32> Order;
	for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
	{
		Order.Add(ComponentIndex);
	}
	Order.Sort([this](const int32 A, const int32 B) { return ComponentReadingLess(Components[A], Components[B]); });
	if (!IsPreserveMode() && Settings.ReadersFollowProviders > 0) { Order = OrderReadersAfterProviders(Order); }
	if (!IsPreserveMode() && Settings.bBoundEventsFollowBinder) { Order = OrderBoundEventsAfterBinder(Order); }
	if (IsPreserveMode() || Snapshot.CommentGroups.IsEmpty()) { return Order; }

	// Subsections that share a comment read consecutively, at the place of the earliest one. Lifecycle
	// bands still come first: only subsections of one band are grouped. A data-only island that shares
	// a comment follows the earliest execution subsection of that comment.
	TArray<int32> Position;
	Position.SetNum(Components.Num());
	for (int32 Rank = 0; Rank < Order.Num(); ++Rank)
	{
		Position[Order[Rank]] = Rank;
	}
	TArray<int32> Parent;
	Parent.SetNum(Components.Num());
	for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
	{
		Parent[ComponentIndex] = ComponentIndex;
	}
	const auto Find = [&Parent](int32 ComponentIndex)
	{
		while (Parent[ComponentIndex] != ComponentIndex)
		{
			Parent[ComponentIndex] = Parent[Parent[ComponentIndex]];
			ComponentIndex = Parent[ComponentIndex];
		}
		return ComponentIndex;
	};
	const auto Union = [&Find, &Parent, &Position](const int32 A, const int32 B)
	{
		const int32 RootA = Find(A);
		const int32 RootB = Find(B);
		if (RootA == RootB) { return; }
		if (Position[RootA] < Position[RootB]) { Parent[RootB] = RootA; }
		else
		{
			Parent[RootA] = RootB;
		}
	};
	const auto HasExecution = [this](const FComponentState& Component)
	{
		return Component.Nodes.ContainsByPredicate([this](const int32 NodeIndex)
												   { return IsExecutionParticipant(Nodes[NodeIndex]); });
	};
	// A subsection whose every root has an execution input is unreachable code, not an entry point, so
	// it has no lifecycle band of its own and follows its comment like a data-only island.
	const auto IsDetached = [this](const FComponentState& Component)
	{
		if (Component.Roots.IsEmpty()) { return false; }
		for (const int32 Root : Component.Roots)
		{
			const bool bHasExecutionInput = Nodes[Root].Ports.ContainsByPredicate(
				[](const FPortState& Port)
				{
					return Port.Snapshot.Kind == EPortKind::Execution && Port.Snapshot.Direction == EPortDirection::Input;
				}
			);
			if (!bHasExecutionInput) { return false; }
		}
		return true;
	};
	// A follower joins one execution group at most, so two comments cannot merge two bands.
	TSet<int32> JoinedDataOnly;
	for (const FCommentGroupSnapshot& Group : Snapshot.CommentGroups)
	{
		TArray<int32> Grouped;
		for (const FNodeKey& Member : Group.Members)
		{
			const int32* NodeIndex = NodeByKey.Find(Member);
			if (NodeIndex != nullptr && Nodes[*NodeIndex].Component != INDEX_NONE)
			{
				Grouped.AddUnique(Nodes[*NodeIndex].Component);
			}
		}
		Grouped.Sort([&Position](const int32 A, const int32 B) { return Position[A] < Position[B]; });
		int32 FirstExecution = INDEX_NONE;
		TMap<int32, int32> FirstInBand;
		TArray<int32> DataOnly;
		for (const int32 ComponentIndex : Grouped)
		{
			const FComponentState& Component = Components[ComponentIndex];
			if (!HasExecution(Component) || IsDetached(Component))
			{
				DataOnly.Add(ComponentIndex);
				continue;
			}
			if (FirstExecution == INDEX_NONE) { FirstExecution = ComponentIndex; }
			const int32 Band = Settings.bOrderSubsectionsByLifecycle ? Component.LifecyclePriority : 0;
			if (const int32* First = FirstInBand.Find(Band)) { Union(*First, ComponentIndex); }
			else
			{
				FirstInBand.Add(Band, ComponentIndex);
			}
		}
		if (FirstExecution == INDEX_NONE) { continue; }
		for (const int32 ComponentIndex : DataOnly)
		{
			if (JoinedDataOnly.Contains(ComponentIndex)) { continue; }
			JoinedDataOnly.Add(ComponentIndex);
			Union(FirstExecution, ComponentIndex);
		}
	}

	// A group is read where its first leading subsection would be; its followers come after it.
	TMap<int32, TArray<int32>> LeadersByRoot;
	TMap<int32, TArray<int32>> FollowersByRoot;
	for (const int32 ComponentIndex : Order)
	{
		const int32 Root = Find(ComponentIndex);
		(JoinedDataOnly.Contains(ComponentIndex) ? FollowersByRoot : LeadersByRoot).FindOrAdd(Root).Add(ComponentIndex);
	}
	TArray<int32> Grouped;
	Grouped.Reserve(Order.Num());
	TSet<int32> EmittedRoots;
	for (const int32 ComponentIndex : Order)
	{
		const int32 Root = Find(ComponentIndex);
		if (EmittedRoots.Contains(Root) || JoinedDataOnly.Contains(ComponentIndex)) { continue; }
		EmittedRoots.Add(Root);
		Grouped.Append(LeadersByRoot.FindChecked(Root));
		if (const TArray<int32>* Followers = FollowersByRoot.Find(Root)) { Grouped.Append(*Followers); }
	}
	return Grouped;
}

TArray<int32> FLayoutBuilder::OrderReadersAfterProviders(const TConstArrayView<int32> Order) const
{
	const int32 Count = Components.Num();
	TArray<int32> Position;
	Position.Init(MAX_int32, Count);
	for (int32 Rank = 0; Rank < Order.Num(); ++Rank)
	{
		Position[Order[Rank]] = Rank;
	}
	const auto Band = [this](const int32 ComponentIndex)
	{ return Settings.bOrderSubsectionsByLifecycle ? Components[ComponentIndex].LifecyclePriority : 0; };
	TArray<TArray<int32>> Providers;
	TArray<TArray<int32>> Readers;
	Providers.SetNum(Count);
	Readers.SetNum(Count);
	for (const FDataEdgeState& Edge : DataEdges)
	{
		const FNodeState& Source = Nodes[Edge.SourceNode];
		const FNodeState& Target = Nodes[Edge.TargetNode];
		// Exec nodes only: their subsections are fixed before inputs join one, so the order read for
		// input ownership and the final order agree.
		if (!IsExecutionParticipant(Source) || !IsExecutionParticipant(Target)
			|| !Components.IsValidIndex(Source.Component) || !Components.IsValidIndex(Target.Component)
			|| Source.Component == Target.Component || Band(Source.Component) != Band(Target.Component))
		{
			continue;
		}
		Providers[Target.Component].AddUnique(Source.Component);
		Readers[Source.Component].AddUnique(Target.Component);
	}
	const auto ByPosition = [&Position](const int32 A, const int32 B) { return Position[A] < Position[B]; };
	for (int32 ComponentIndex = 0; ComponentIndex < Count; ++ComponentIndex)
	{
		Providers[ComponentIndex].Sort(ByPosition);
		Readers[ComponentIndex].Sort(ByPosition);
	}
	TArray<int32> Reordered;
	Reordered.Reserve(Order.Num());
	TBitArray<> Visited(false, Count);
	TFunction<void(int32)> Emit;
	Emit = [&](const int32 ComponentIndex)
	{
		if (Visited[ComponentIndex]) { return; }
		Visited[ComponentIndex] = true;
		for (const int32 Provider : Providers[ComponentIndex])
		{
			Emit(Provider);
		}
		Reordered.Add(ComponentIndex);
		if (Settings.ReadersFollowProviders < 2) { return; }
		for (const int32 Reader : Readers[ComponentIndex])
		{
			Emit(Reader);
		}
	};
	for (const int32 ComponentIndex : Order)
	{
		Emit(ComponentIndex);
	}
	return Reordered;
}

bool FLayoutBuilder::IsBoundEventEdge(const FDataEdgeState& Edge) const
{
	const FNodeState& Source = Nodes[Edge.SourceNode];
	const FNodeState& Target = Nodes[Edge.TargetNode];
	return GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.bDelegate && IsExecutionParticipant(Source)
		&& IsExecutionParticipant(Target) && Components.IsValidIndex(Source.Component)
		&& Components.IsValidIndex(Target.Component) && Source.Component != Target.Component;
}

TArray<int32> FLayoutBuilder::OrderBoundEventsAfterBinder(const TConstArrayView<int32> Order) const
{
	const int32 Count = Components.Num();
	TArray<int32> Position;
	Position.Init(MAX_int32, Count);
	for (int32 Rank = 0; Rank < Order.Num(); ++Rank)
	{
		Position[Order[Rank]] = Rank;
	}
	// Each bound event follows the earliest subsection that binds it.
	TArray<int32> Binder;
	Binder.Init(INDEX_NONE, Count);
	for (const FDataEdgeState& Edge : DataEdges)
	{
		if (!IsBoundEventEdge(Edge)) { continue; }
		int32& Current = Binder[Nodes[Edge.SourceNode].Component];
		const int32 Candidate = Nodes[Edge.TargetNode].Component;
		if (Current == INDEX_NONE || Position[Candidate] < Position[Current]) { Current = Candidate; }
	}
	TArray<TArray<int32>> Bound;
	Bound.SetNum(Count);
	for (const int32 ComponentIndex : Order)
	{
		if (Binder[ComponentIndex] != INDEX_NONE) { Bound[Binder[ComponentIndex]].Add(ComponentIndex); }
	}
	TArray<int32> Reordered;
	Reordered.Reserve(Order.Num());
	TBitArray<> Visited(false, Count);
	TFunction<void(int32)> Emit;
	Emit = [&](const int32 ComponentIndex)
	{
		if (Visited[ComponentIndex]) { return; }
		Visited[ComponentIndex] = true;
		Reordered.Add(ComponentIndex);
		for (const int32 Event : Bound[ComponentIndex])
		{
			Emit(Event);
		}
	};
	for (const int32 ComponentIndex : Order)
	{
		if (Binder[ComponentIndex] == INDEX_NONE) { Emit(ComponentIndex); }
	}
	// Events that bind each other in a cycle keep the order.
	for (const int32 ComponentIndex : Order)
	{
		Emit(ComponentIndex);
	}
	return Reordered;
}

void FLayoutBuilder::AttachProvidersToEarliestReader(const TConstArrayView<int32> NodeOrder)
{
	// Each provider joins the subsection of its earliest reader in reading order, counting readers
	// reached through other providers. Execution-only components are ranked first, so ownership
	// cannot feed back into the order that decided it.
	for (FComponentState& Component : Components)
	{
		Component.Nodes.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });
		ResolveComponentRoots(Component);
	}
	const TArray<int32> ComponentsByReading = OrderComponentsForReading();

	TArray<int32> EarliestRank;
	EarliestRank.Init(MAX_int32, Nodes.Num());
	for (int32 Rank = 0; Rank < ComponentsByReading.Num(); ++Rank)
	{
		for (const int32 NodeIndex : Components[ComponentsByReading[Rank]].Nodes)
		{
			EarliestRank[NodeIndex] = Rank;
		}
	}
	// Ranks only decrease and are bounded, so this terminates, also on provider cycles.
	for (bool bChanged = true; bChanged;)
	{
		bChanged = false;
		for (const int32 NodeIndex : NodeOrder)
		{
			if (Nodes[NodeIndex].Component != INDEX_NONE) { continue; }
			for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
			{
				const int32 TargetRank = EarliestRank[DataEdges[EdgeIndex].TargetNode];
				if (TargetRank < EarliestRank[NodeIndex])
				{
					EarliestRank[NodeIndex] = TargetRank;
					bChanged = true;
				}
			}
		}
	}
	for (const int32 NodeIndex : NodeOrder)
	{
		if (Nodes[NodeIndex].Component != INDEX_NONE || EarliestRank[NodeIndex] == MAX_int32) { continue; }
		const int32 ComponentIndex = ComponentsByReading[EarliestRank[NodeIndex]];
		Nodes[NodeIndex].Component = ComponentIndex;
		Components[ComponentIndex].Nodes.Add(NodeIndex);
	}
}

const FPortState& FLayoutBuilder::GetPort(const int32 NodeIndex, const int32 PortIndex) const
{ return Nodes[NodeIndex].Ports[PortIndex]; }

bool FLayoutBuilder::IsExecutionParticipant(const FNodeState& Node) const
{ return !Node.Snapshot.bIsPure || !Node.ExecutionIn.IsEmpty() || !Node.ExecutionOut.IsEmpty(); }

void FLayoutBuilder::BuildPorts(FNodeState& Node, const FNodeSnapshot& SourceNode)
{
	TArray<int32> PortIndices;
	PortIndices.Reserve(SourceNode.Ports.Num());
	for (int32 Index = 0; Index < SourceNode.Ports.Num(); ++Index)
	{
		PortIndices.Add(Index);
	}
	PortIndices.Sort(
		[&SourceNode](const int32 A, const int32 B)
		{
			const FPortSnapshot& Left = SourceNode.Ports[A];
			const FPortSnapshot& Right = SourceNode.Ports[B];
			if (!StableEqual(Left.Key.Value, Right.Key.Value)) { return StableLess(Left.Key.Value, Right.Key.Value); }
			return A < B;
		}
	);

	for (int32 Cursor = 0; Cursor < PortIndices.Num();)
	{
		const FPortSnapshot& Port = SourceNode.Ports[PortIndices[Cursor]];
		int32 End = Cursor + 1;
		while (End < PortIndices.Num() && StableEqual(Port.Key.Value, SourceNode.Ports[PortIndices[End]].Key.Value))
		{
			++End;
		}
		if (!Port.Key.IsValid())
		{
			AddDiagnostic(
				EDiagnosticSeverity::Error,
				EDiagnosticCode::EmptyStableKey,
				SourceNode.Key.Value,
				TEXT("A port has an empty stable key and was omitted.")
			);
		}
		else if (End - Cursor > 1)
		{
			AddDiagnostic(
				EDiagnosticSeverity::Error,
				EDiagnosticCode::DuplicateStableKey,
				Port.Key.Value,
				FString::Printf(
					TEXT("Node '%s' contains duplicate port keys; all duplicates were omitted."), *SourceNode.Key.Value
				)
			);
		}
		else
		{
			FPortSnapshot AcceptedPort = Port;
			const bool bInvalidX = !FMath::IsFinite(AcceptedPort.Offset.X);
			const bool bInvalidY = !FMath::IsFinite(AcceptedPort.Offset.Y);
			if (bInvalidX || bInvalidY)
			{
				AcceptedPort.Offset.X = bInvalidX ? 0.0 : AcceptedPort.Offset.X;
				AcceptedPort.Offset.Y = bInvalidY ? 0.0 : AcceptedPort.Offset.Y;
				AddDiagnostic(
					EDiagnosticSeverity::Warning,
					EDiagnosticCode::InvalidNodeGeometry,
					Port.Key.Value,
					FString::Printf(
						TEXT("Port '%s/%s' has a non-finite offset; invalid axes were clamped to zero."),
						*SourceNode.Key.Value,
						*Port.Key.Value
					)
				);
			}
			const int32 PortIndex = Node.Ports.Add(FPortState{ MoveTemp(AcceptedPort) });
			Node.PortByKey.Add(Port.Key, PortIndex);
		}
		Cursor = End;
	}
}

void FLayoutBuilder::BuildNodes()
{
	TArray<int32> NodeIndices;
	NodeIndices.Reserve(Snapshot.Nodes.Num());
	for (int32 Index = 0; Index < Snapshot.Nodes.Num(); ++Index)
	{
		NodeIndices.Add(Index);
	}
	NodeIndices.Sort(
		[this](const int32 A, const int32 B)
		{
			const FString& Left = Snapshot.Nodes[A].Key.Value;
			const FString& Right = Snapshot.Nodes[B].Key.Value;
			return StableEqual(Left, Right) ? A < B : StableLess(Left, Right);
		}
	);

	for (int32 Cursor = 0; Cursor < NodeIndices.Num();)
	{
		const FNodeSnapshot& SourceNode = Snapshot.Nodes[NodeIndices[Cursor]];
		int32 End = Cursor + 1;
		while (End < NodeIndices.Num() && StableEqual(SourceNode.Key.Value, Snapshot.Nodes[NodeIndices[End]].Key.Value))
		{
			++End;
		}
		if (!SourceNode.Key.IsValid())
		{
			AddDiagnostic(
				EDiagnosticSeverity::Error,
				EDiagnosticCode::EmptyStableKey,
				TEXT("<node>"),
				TEXT("A node has an empty stable key and was omitted.")
			);
		}
		else if (End - Cursor > 1)
		{
			AddDiagnostic(
				EDiagnosticSeverity::Error,
				EDiagnosticCode::DuplicateStableKey,
				SourceNode.Key.Value,
				TEXT("Duplicate node keys are ambiguous; all nodes with this key were omitted.")
			);
		}
		else
		{
			FNodeState Node;
			Node.Snapshot = SourceNode;
			Node.Snapshot.Ports.Reset();
			const bool bInvalidWidth = !FMath::IsFinite(SourceNode.Size.X) || SourceNode.Size.X <= 0.0;
			const bool bInvalidHeight = !FMath::IsFinite(SourceNode.Size.Y) || SourceNode.Size.Y <= 0.0;
			if (bInvalidWidth || bInvalidHeight)
			{
				Node.Snapshot.Size.X = bInvalidWidth ? 1.0 : SourceNode.Size.X;
				Node.Snapshot.Size.Y = bInvalidHeight ? 1.0 : SourceNode.Size.Y;
				AddDiagnostic(
					EDiagnosticSeverity::Warning,
					EDiagnosticCode::InvalidNodeGeometry,
					SourceNode.Key.Value,
					TEXT("Non-finite or non-positive node dimensions were clamped to one layout unit.")
				);
			}
			if (Node.Snapshot.bHasOriginalPosition
				&& (!FMath::IsFinite(Node.Snapshot.OriginalPosition.X)
					|| !FMath::IsFinite(Node.Snapshot.OriginalPosition.Y)))
			{
				Node.Snapshot.OriginalPosition = FVector2D::ZeroVector;
				Node.Snapshot.bHasOriginalPosition = false;
				AddDiagnostic(
					EDiagnosticSeverity::Warning,
					EDiagnosticCode::InvalidNodeGeometry,
					SourceNode.Key.Value,
					TEXT("A non-finite authored position was ignored.")
				);
			}
			BuildPorts(Node, SourceNode);
			const int32 NodeIndex = Nodes.Add(MoveTemp(Node));
			NodeByKey.Add(SourceNode.Key, NodeIndex);
			bHasAuthoredLayout |= Nodes[NodeIndex].Snapshot.bHasOriginalPosition;
		}
		Cursor = End;
	}
}

bool FLayoutBuilder::ResolveEndpoint(
	const FPortReference& Reference,
	const EPortDirection Direction,
	const EPortKind Kind,
	int32& OutNode,
	int32& OutPort,
	const FString& EdgeKey
)
{
	const int32* FoundNode = NodeByKey.Find(Reference.Node);
	if (FoundNode == nullptr)
	{
		AddDiagnostic(
			EDiagnosticSeverity::Error,
			EDiagnosticCode::MissingEndpointNode,
			EdgeKey,
			FString::Printf(TEXT("Edge endpoint node '%s' is absent or invalid."), *Reference.Node.Value)
		);
		return false;
	}
	const int32* FoundPort = Nodes[*FoundNode].PortByKey.Find(Reference.Port);
	if (FoundPort == nullptr)
	{
		AddDiagnostic(
			EDiagnosticSeverity::Error,
			EDiagnosticCode::MissingEndpointPort,
			EdgeKey,
			FString::Printf(
				TEXT("Edge endpoint port '%s/%s' is absent or invalid."), *Reference.Node.Value, *Reference.Port.Value
			)
		);
		return false;
	}
	const FPortSnapshot& Port = Nodes[*FoundNode].Ports[*FoundPort].Snapshot;
	if (Port.Direction != Direction || Port.Kind != Kind)
	{
		AddDiagnostic(
			EDiagnosticSeverity::Error,
			EDiagnosticCode::EndpointPortMismatch,
			EdgeKey,
			FString::Printf(
				TEXT("Edge endpoint '%s/%s' has the wrong direction or kind."), *Reference.Node.Value, *Reference.Port.Value
			)
		);
		return false;
	}
	OutNode = *FoundNode;
	OutPort = *FoundPort;
	return true;
}

void FLayoutBuilder::BuildExecutionEdges(const TMap<FEdgeKey, int32>& EdgeKeyCounts)
{
	TArray<int32> EdgeIndices;
	for (int32 Index = 0; Index < Snapshot.ExecutionEdges.Num(); ++Index)
	{
		EdgeIndices.Add(Index);
	}
	EdgeIndices.Sort(
		[this](const int32 A, const int32 B)
		{
			const FString& Left = Snapshot.ExecutionEdges[A].Key.Value;
			const FString& Right = Snapshot.ExecutionEdges[B].Key.Value;
			return StableEqual(Left, Right) ? A < B : StableLess(Left, Right);
		}
	);

	for (const int32 SourceIndex : EdgeIndices)
	{
		const FExecutionEdgeSnapshot& SourceEdge = Snapshot.ExecutionEdges[SourceIndex];
		const int32* Count = EdgeKeyCounts.Find(SourceEdge.Key);
		if (!SourceEdge.Key.IsValid())
		{
			AddDiagnostic(
				EDiagnosticSeverity::Error,
				EDiagnosticCode::EmptyStableKey,
				TEXT("<execution-edge>"),
				TEXT("An execution edge has an empty stable key and was omitted.")
			);
			continue;
		}
		if (Count != nullptr && *Count > 1)
		{
			if (!ReportedDuplicateEdgeKeys.Contains(SourceEdge.Key))
			{
				ReportedDuplicateEdgeKeys.Add(SourceEdge.Key);
				AddDiagnostic(
					EDiagnosticSeverity::Error,
					EDiagnosticCode::DuplicateStableKey,
					SourceEdge.Key.Value,
					TEXT("Duplicate edge keys are ambiguous; all edges with this key were omitted.")
				);
			}
			continue;
		}

		FExecutionEdgeState Edge;
		Edge.Snapshot = SourceEdge;
		const bool bSourceValid = ResolveEndpoint(
			SourceEdge.Source,
			EPortDirection::Output,
			EPortKind::Execution,
			Edge.SourceNode,
			Edge.SourcePort,
			SourceEdge.Key.Value
		);
		const bool bTargetValid = ResolveEndpoint(
			SourceEdge.Target,
			EPortDirection::Input,
			EPortKind::Execution,
			Edge.TargetNode,
			Edge.TargetPort,
			SourceEdge.Key.Value
		);
		if (!bSourceValid || !bTargetValid) { continue; }
		const int32 PortOrder = GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.SemanticOrder;
		Edge.EffectiveBranchOrder = SourceEdge.BranchOrder == INDEX_NONE ? PortOrder : SourceEdge.BranchOrder;
		const int32 EdgeIndex = ExecutionEdges.Add(MoveTemp(Edge));
		Nodes[ExecutionEdges[EdgeIndex].SourceNode].ExecutionOut.Add(EdgeIndex);
		Nodes[ExecutionEdges[EdgeIndex].TargetNode].ExecutionIn.Add(EdgeIndex);
	}
}

void FLayoutBuilder::BuildDataEdges(const TMap<FEdgeKey, int32>& EdgeKeyCounts)
{
	TArray<int32> EdgeIndices;
	for (int32 Index = 0; Index < Snapshot.DataEdges.Num(); ++Index)
	{
		EdgeIndices.Add(Index);
	}
	EdgeIndices.Sort(
		[this](const int32 A, const int32 B)
		{
			const FString& Left = Snapshot.DataEdges[A].Key.Value;
			const FString& Right = Snapshot.DataEdges[B].Key.Value;
			return StableEqual(Left, Right) ? A < B : StableLess(Left, Right);
		}
	);

	for (const int32 SourceIndex : EdgeIndices)
	{
		const FDataEdgeSnapshot& SourceEdge = Snapshot.DataEdges[SourceIndex];
		const int32* Count = EdgeKeyCounts.Find(SourceEdge.Key);
		if (!SourceEdge.Key.IsValid())
		{
			AddDiagnostic(
				EDiagnosticSeverity::Error,
				EDiagnosticCode::EmptyStableKey,
				TEXT("<data-edge>"),
				TEXT("A data edge has an empty stable key and was omitted.")
			);
			continue;
		}
		if (Count != nullptr && *Count > 1)
		{
			if (!ReportedDuplicateEdgeKeys.Contains(SourceEdge.Key))
			{
				ReportedDuplicateEdgeKeys.Add(SourceEdge.Key);
				AddDiagnostic(
					EDiagnosticSeverity::Error,
					EDiagnosticCode::DuplicateStableKey,
					SourceEdge.Key.Value,
					TEXT("Duplicate edge keys are ambiguous; all edges with this key were omitted.")
				);
			}
			continue;
		}

		FDataEdgeState Edge;
		Edge.Snapshot = SourceEdge;
		const bool bSourceValid = ResolveEndpoint(
			SourceEdge.Source, EPortDirection::Output, EPortKind::Data, Edge.SourceNode, Edge.SourcePort, SourceEdge.Key.Value
		);
		const bool bTargetValid = ResolveEndpoint(
			SourceEdge.Target, EPortDirection::Input, EPortKind::Data, Edge.TargetNode, Edge.TargetPort, SourceEdge.Key.Value
		);
		if (!bSourceValid || !bTargetValid) { continue; }
		const int32 EdgeIndex = DataEdges.Add(MoveTemp(Edge));
		Nodes[DataEdges[EdgeIndex].SourceNode].DataOut.Add(EdgeIndex);
		Nodes[DataEdges[EdgeIndex].TargetNode].DataIn.Add(EdgeIndex);
	}
}

void FLayoutBuilder::SortIncidentEdges()
{
	for (FNodeState& Node : Nodes)
	{
		Node.ExecutionOut.Sort(
			[this](const int32 A, const int32 B)
			{
				const FExecutionEdgeState& Left = ExecutionEdges[A];
				const FExecutionEdgeState& Right = ExecutionEdges[B];
				if (Left.EffectiveBranchOrder != Right.EffectiveBranchOrder)
				{
					return Left.EffectiveBranchOrder < Right.EffectiveBranchOrder;
				}
				return StableLess(Left.Snapshot.Key.Value, Right.Snapshot.Key.Value);
			}
		);
		Node.ExecutionIn.Sort(
			[this](const int32 A, const int32 B)
			{
				const FExecutionEdgeState& Left = ExecutionEdges[A];
				const FExecutionEdgeState& Right = ExecutionEdges[B];
				const FString& LeftNode = Nodes[Left.SourceNode].Snapshot.Key.Value;
				const FString& RightNode = Nodes[Right.SourceNode].Snapshot.Key.Value;
				return StableEqual(LeftNode, RightNode) ? StableLess(Left.Snapshot.Key.Value, Right.Snapshot.Key.Value)
														: StableLess(LeftNode, RightNode);
			}
		);
		Node.DataOut.Sort([this](const int32 A, const int32 B)
						  { return StableLess(DataEdges[A].Snapshot.Key.Value, DataEdges[B].Snapshot.Key.Value); });
		Node.DataIn.Sort(
			[this](const int32 A, const int32 B)
			{
				const FDataEdgeState& Left = DataEdges[A];
				const FDataEdgeState& Right = DataEdges[B];
				const int32 LeftOrder = GetPort(Left.TargetNode, Left.TargetPort).Snapshot.SemanticOrder;
				const int32 RightOrder = GetPort(Right.TargetNode, Right.TargetPort).Snapshot.SemanticOrder;
				return LeftOrder == RightOrder ? StableLess(Left.Snapshot.Key.Value, Right.Snapshot.Key.Value)
											   : LeftOrder < RightOrder;
			}
		);
	}
}

void FLayoutBuilder::BuildEdges()
{
	TMap<FEdgeKey, int32> EdgeKeyCounts;
	for (const FExecutionEdgeSnapshot& Edge : Snapshot.ExecutionEdges)
	{
		if (Edge.Key.IsValid()) { ++EdgeKeyCounts.FindOrAdd(Edge.Key); }
	}
	for (const FDataEdgeSnapshot& Edge : Snapshot.DataEdges)
	{
		if (Edge.Key.IsValid()) { ++EdgeKeyCounts.FindOrAdd(Edge.Key); }
	}
	BuildExecutionEdges(EdgeKeyCounts);
	BuildDataEdges(EdgeKeyCounts);
	SortIncidentEdges();

	for (const FNodeState& Node : Nodes)
	{
		if (Node.Snapshot.bIsPure && (!Node.ExecutionIn.IsEmpty() || !Node.ExecutionOut.IsEmpty()))
		{
			AddDiagnostic(
				EDiagnosticSeverity::Warning,
				EDiagnosticCode::PureNodeHasExecutionEdge,
				Node.Snapshot.Key.Value,
				TEXT("A node marked pure has execution edges and will be treated as impure.")
			);
		}
	}
}

void FLayoutBuilder::BuildComponents() { BuildExecutionSubsectionComponents(); }

void FLayoutBuilder::BuildExecutionSubsectionComponents()
{
	TArray<TArray<int32>> ExecutionNeighbours;
	TArray<TArray<int32>> DataNeighbours;
	ExecutionNeighbours.SetNum(Nodes.Num());
	DataNeighbours.SetNum(Nodes.Num());
	const auto Connect = [](TArray<TArray<int32>>& Neighbours, const int32 A, const int32 B)
	{
		Neighbours[A].AddUnique(B);
		Neighbours[B].AddUnique(A);
	};
	for (const FExecutionEdgeState& Edge : ExecutionEdges)
	{
		Connect(ExecutionNeighbours, Edge.SourceNode, Edge.TargetNode);
	}
	for (const FDataEdgeState& Edge : DataEdges)
	{
		Connect(DataNeighbours, Edge.SourceNode, Edge.TargetNode);
	}
	for (TArray<int32>& Neighbours : ExecutionNeighbours)
	{
		Neighbours.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });
	}
	for (TArray<int32>& Neighbours : DataNeighbours)
	{
		Neighbours.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });
	}

	TArray<int32> ReadingOrder;
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		ReadingOrder.Add(NodeIndex);
	}
	ReadingOrder.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });

	for (const int32 StartNode : ReadingOrder)
	{
		if (!IsExecutionParticipant(Nodes[StartNode]) || Nodes[StartNode].Component != INDEX_NONE) { continue; }
		const int32 ComponentIndex = Components.AddDefaulted();
		TArray<int32> Queue{ StartNode };
		Nodes[StartNode].Component = ComponentIndex;
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			const int32 NodeIndex = Queue[Head];
			Components[ComponentIndex].Nodes.Add(NodeIndex);
			for (const int32 Neighbour : ExecutionNeighbours[NodeIndex])
			{
				if (Nodes[Neighbour].Component == INDEX_NONE)
				{
					Nodes[Neighbour].Component = ComponentIndex;
					Queue.Add(Neighbour);
				}
			}
		}
	}

	if (!IsPreserveMode()) { AttachProvidersToEarliestReader(ReadingOrder); }
	bool bAttachedProvider = IsPreserveMode();
	while (bAttachedProvider)
	{
		bAttachedProvider = false;
		for (const int32 NodeIndex : ReadingOrder)
		{
			if (Nodes[NodeIndex].Component != INDEX_NONE) { continue; }
			TArray<int32> PlacedTargets;
			for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
			{
				const int32 TargetNode = DataEdges[EdgeIndex].TargetNode;
				if (Nodes[TargetNode].Component != INDEX_NONE) { PlacedTargets.AddUnique(TargetNode); }
			}
			if (PlacedTargets.IsEmpty()) { continue; }
			PlacedTargets.Sort(
				[this, NodeIndex](const int32 A, const int32 B)
				{
					const FNodeSnapshot& Source = Nodes[NodeIndex].Snapshot;
					const FNodeSnapshot& Left = Nodes[A].Snapshot;
					const FNodeSnapshot& Right = Nodes[B].Snapshot;
					if (Source.bHasOriginalPosition && Left.bHasOriginalPosition && Right.bHasOriginalPosition)
					{
						const double LeftDistance = FVector2D::DistSquared(Source.OriginalPosition, Left.OriginalPosition);
						const double RightDistance =
							FVector2D::DistSquared(Source.OriginalPosition, Right.OriginalPosition);
						if (LeftDistance != RightDistance) { return LeftDistance < RightDistance; }
					}
					return AuthoredNodeLess(A, B);
				}
			);
			const int32 ComponentIndex = Nodes[PlacedTargets[0]].Component;
			Nodes[NodeIndex].Component = ComponentIndex;
			Components[ComponentIndex].Nodes.Add(NodeIndex);
			bAttachedProvider = true;
		}
	}

	for (const int32 StartNode : ReadingOrder)
	{
		if (Nodes[StartNode].Component != INDEX_NONE) { continue; }
		const int32 ComponentIndex = Components.AddDefaulted();
		TArray<int32> Queue{ StartNode };
		Nodes[StartNode].Component = ComponentIndex;
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			const int32 NodeIndex = Queue[Head];
			Components[ComponentIndex].Nodes.Add(NodeIndex);
			for (const int32 Neighbour : DataNeighbours[NodeIndex])
			{
				if (Nodes[Neighbour].Component == INDEX_NONE)
				{
					Nodes[Neighbour].Component = ComponentIndex;
					Queue.Add(Neighbour);
				}
			}
		}
	}

	for (FComponentState& Component : Components)
	{
		Component.Nodes.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });
		Component.StableKey = Nodes[Component.Nodes[0]].Snapshot.Key.Value;
		for (const int32 NodeIndex : Component.Nodes)
		{
			const FString& NodeKey = Nodes[NodeIndex].Snapshot.Key.Value;
			if (StableLess(NodeKey, Component.StableKey)) { Component.StableKey = NodeKey; }
		}
		ResolveComponentRoots(Component);
		const FNodeSnapshot& Anchor = Nodes[Component.AnchorNode].Snapshot;
		Component.bHasAuthoredAnchor = Anchor.bHasOriginalPosition;
		Component.AuthoredAnchor = Anchor.OriginalPosition;
	}

	// Reflow reads subsections in an order decided without authored positions.
	TArray<int32> ComponentOrder = OrderComponentsForReading();
	if (IsPreserveMode())
	{
		ComponentOrder.Sort(
			[this](const int32 A, const int32 B)
			{
				const FComponentState& Left = Components[A];
				const FComponentState& Right = Components[B];
				if (Left.bHasAuthoredAnchor != Right.bHasAuthoredAnchor) { return Left.bHasAuthoredAnchor; }
				if (Left.bHasAuthoredAnchor)
				{
					if (Left.AuthoredAnchor.Y != Right.AuthoredAnchor.Y)
					{
						return Left.AuthoredAnchor.Y < Right.AuthoredAnchor.Y;
					}
					if (Left.AuthoredAnchor.X != Right.AuthoredAnchor.X)
					{
						return Left.AuthoredAnchor.X < Right.AuthoredAnchor.X;
					}
				}
				return StableLess(Left.StableKey, Right.StableKey);
			}
		);
	}
	TArray<FComponentState> AuthoredComponents;
	AuthoredComponents.Reserve(Components.Num());
	for (const int32 OldComponentIndex : ComponentOrder)
	{
		const int32 NewComponentIndex = AuthoredComponents.Num();
		AuthoredComponents.Add(MoveTemp(Components[OldComponentIndex]));
		for (const int32 NodeIndex : AuthoredComponents.Last().Nodes)
		{
			Nodes[NodeIndex].Component = NewComponentIndex;
		}
	}
	Components = MoveTemp(AuthoredComponents);

	// A Blueprint reads as one document when every independent execution island begins on the
	// same major-grid column. Use the scope-wide authored median so the shared column minimizes
	// total horizontal movement. Data-only islands remain independent.
	TArray<int32> ComponentsByAnchorX;
	for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
	{
		const FComponentState& Component = Components[ComponentIndex];
		if (!Component.bHasAuthoredAnchor || Component.AnchorNode == INDEX_NONE) { continue; }
		bool bHasExecutionOutput = false;
		for (const FPortState& Port : Nodes[Component.AnchorNode].Ports)
		{
			bHasExecutionOutput |= Port.Snapshot.Kind == EPortKind::Execution
								&& Port.Snapshot.Direction == EPortDirection::Output;
		}
		if (bHasExecutionOutput) { ComponentsByAnchorX.Add(ComponentIndex); }
	}
	if (!ComponentsByAnchorX.IsEmpty())
	{
		TArray<double> AuthoredRootXs;
		AuthoredRootXs.Reserve(ComponentsByAnchorX.Num());
		for (const int32 ComponentIndex : ComponentsByAnchorX)
		{
			AuthoredRootXs.Add(Components[ComponentIndex].AuthoredAnchor.X);
		}
		const double SharedAnchorX = SnapNearest(Median(MoveTemp(AuthoredRootXs)), LayoutCell());
		for (const int32 ComponentIndex : ComponentsByAnchorX)
		{
			Components[ComponentIndex].AuthoredAnchor.X = SharedAnchorX;
		}
	}
}

void FLayoutBuilder::VisitTarjan(
	const int32 NodeIndex,
	int32& NextIndex,
	TArray<int32>& Indices,
	TArray<int32>& LowLinks,
	TArray<int32>& Stack,
	TBitArray<>& OnStack,
	TArray<TArray<int32>>& FoundSccs
)
{
	Indices[NodeIndex] = NextIndex;
	LowLinks[NodeIndex] = NextIndex;
	++NextIndex;
	Stack.Add(NodeIndex);
	OnStack[NodeIndex] = true;

	TArray<int32> Successors;
	for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
	{
		Successors.Add(ExecutionEdges[EdgeIndex].TargetNode);
	}
	Successors.Sort([this](const int32 A, const int32 B)
					{ return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value); });
	int32 Previous = INDEX_NONE;
	for (const int32 Successor : Successors)
	{
		if (Successor == Previous) { continue; }
		Previous = Successor;
		if (Indices[Successor] == INDEX_NONE)
		{
			VisitTarjan(Successor, NextIndex, Indices, LowLinks, Stack, OnStack, FoundSccs);
			LowLinks[NodeIndex] = FMath::Min(LowLinks[NodeIndex], LowLinks[Successor]);
		}
		else if (OnStack[Successor]) { LowLinks[NodeIndex] = FMath::Min(LowLinks[NodeIndex], Indices[Successor]); }
	}

	if (LowLinks[NodeIndex] != Indices[NodeIndex]) { return; }
	TArray<int32>& SccNodes = FoundSccs.AddDefaulted_GetRef();
	while (!Stack.IsEmpty())
	{
		const int32 Popped = Stack.Pop(EAllowShrinking::No);
		OnStack[Popped] = false;
		SccNodes.Add(Popped);
		if (Popped == NodeIndex) { break; }
	}
}

void FLayoutBuilder::NormalizeSccs(TArray<TArray<int32>> FoundSccs)
{
	for (TArray<int32>& Found : FoundSccs)
	{
		Found.Sort([this](const int32 A, const int32 B)
				   { return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value); });
	}
	FoundSccs.Sort([this](const TArray<int32>& A, const TArray<int32>& B)
				   { return StableLess(Nodes[A[0]].Snapshot.Key.Value, Nodes[B[0]].Snapshot.Key.Value); });

	for (TArray<int32>& Found : FoundSccs)
	{
		FSccState Scc;
		Scc.StableKey = Nodes[Found[0]].Snapshot.Key.Value;
		Scc.Component = Nodes[Found[0]].Component;
		Scc.Nodes = MoveTemp(Found);
		const int32 SccIndex = Sccs.Add(MoveTemp(Scc));
		for (const int32 NodeIndex : Sccs[SccIndex].Nodes)
		{
			Nodes[NodeIndex].Scc = SccIndex;
		}
	}
}

void FLayoutBuilder::BuildExecutionSccs()
{
	TArray<int32> Indices;
	TArray<int32> LowLinks;
	Indices.Init(INDEX_NONE, Nodes.Num());
	LowLinks.Init(INDEX_NONE, Nodes.Num());
	TArray<int32> Stack;
	TBitArray<> OnStack(false, Nodes.Num());
	TArray<TArray<int32>> FoundSccs;
	int32 NextIndex = 0;
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (IsExecutionParticipant(Nodes[NodeIndex]) && Indices[NodeIndex] == INDEX_NONE)
		{
			VisitTarjan(NodeIndex, NextIndex, Indices, LowLinks, Stack, OnStack, FoundSccs);
		}
	}
	NormalizeSccs(MoveTemp(FoundSccs));

	for (const FSccState& Scc : Sccs)
	{
		bool bCycle = Scc.Nodes.Num() > 1;
		if (!bCycle)
		{
			const int32 NodeIndex = Scc.Nodes[0];
			for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
			{
				bCycle |= ExecutionEdges[EdgeIndex].TargetNode == NodeIndex;
			}
		}
		if (bCycle)
		{
			++Plan.Statistics.CondensedExecutionCycleCount;
			AddDiagnostic(
				EDiagnosticSeverity::Information,
				EDiagnosticCode::ExecutionCycleCondensed,
				Scc.StableKey,
				FString::Printf(TEXT("Condensed an execution cycle containing %d node(s)."), Scc.Nodes.Num())
			);
		}
	}
}

void FLayoutBuilder::RankExecutionSccs()
{
	for (const FExecutionEdgeState& Edge : ExecutionEdges)
	{
		const int32 SourceScc = Nodes[Edge.SourceNode].Scc;
		const int32 TargetScc = Nodes[Edge.TargetNode].Scc;
		if (SourceScc != TargetScc) { Sccs[SourceScc].Out.Add(TargetScc); }
	}
	for (FSccState& Scc : Sccs)
	{
		Scc.Out.Sort([this](const int32 A, const int32 B) { return StableLess(Sccs[A].StableKey, Sccs[B].StableKey); });
		TArray<int32> Unique;
		for (const int32 Target : Scc.Out)
		{
			if (Unique.IsEmpty() || Unique.Last() != Target) { Unique.Add(Target); }
		}
		Scc.Out = MoveTemp(Unique);
		for (const int32 Target : Scc.Out)
		{
			++Sccs[Target].InDegree;
		}
	}

	TArray<int32> FloatingStarts;
	TArray<int32> Ready;
	for (int32 SccIndex = 0; SccIndex < Sccs.Num(); ++SccIndex)
	{
		const FSccState& Scc = Sccs[SccIndex];
		if (Scc.InDegree != 0) { continue; }
		Ready.Add(SccIndex);
		const bool bFloating = Scc.Nodes.Num() == 1 && !Scc.Out.IsEmpty()
							&& Nodes[Scc.Nodes[0]].Ports.ContainsByPredicate(
								[](const FPortState& Port)
								{
									return Port.Snapshot.Kind == EPortKind::Execution
										&& Port.Snapshot.Direction == EPortDirection::Input;
								}
							);
		if (bFloating) { FloatingStarts.Add(SccIndex); }
	}
	while (!Ready.IsEmpty())
	{
		Ready.Sort([this](const int32 A, const int32 B) { return StableLess(Sccs[A].StableKey, Sccs[B].StableKey); });
		const int32 Source = Ready[0];
		Ready.RemoveAt(0, 1, EAllowShrinking::No);
		for (const int32 Target : Sccs[Source].Out)
		{
			Sccs[Target].Rank = FMath::Max(Sccs[Target].Rank, Sccs[Source].Rank + 1);
			--Sccs[Target].InDegree;
			if (Sccs[Target].InDegree == 0) { Ready.Add(Target); }
		}
	}
	if (Settings.bFloatingStartsBesideReader)
	{
		for (const int32 SccIndex : FloatingStarts)
		{
			int32 Reader = TNumericLimits<int32>::Max();
			for (const int32 Target : Sccs[SccIndex].Out)
			{
				Reader = FMath::Min(Reader, Sccs[Target].Rank);
			}
			Sccs[SccIndex].Rank = FMath::Max(Sccs[SccIndex].Rank, Reader - 1);
		}
	}

	for (const FSccState& Scc : Sccs)
	{
		for (const int32 NodeIndex : Scc.Nodes)
		{
			Nodes[NodeIndex].Rank = Scc.Rank;
		}
	}
}

void FLayoutBuilder::RankLoopBodies()
{
	if (!UsesDocumentRule(Settings.bRankLoopBodies)
		|| !Sccs.ContainsByPredicate([](const FSccState& Scc) { return Scc.Nodes.Num() > 1; }))
	{
		return;
	}
	// In each cycle a depth-first walk from its entries, in stable order and exec pin order, marks the
	// edges that reach a node still on the walk: they close the cycle and are the only backward ones.
	TSet<int32> BackEdges;
	const auto OutEdgesInOrder = [this](const int32 NodeIndex)
	{
		TArray<int32> Edges = Nodes[NodeIndex].ExecutionOut;
		Edges.Sort(
			[this](const int32 A, const int32 B)
			{
				const FExecutionEdgeState& Left = ExecutionEdges[A];
				const FExecutionEdgeState& Right = ExecutionEdges[B];
				const int32 LeftOrder = GetPort(Left.SourceNode, Left.SourcePort).Snapshot.SemanticOrder;
				const int32 RightOrder = GetPort(Right.SourceNode, Right.SourcePort).Snapshot.SemanticOrder;
				if (LeftOrder != RightOrder) { return LeftOrder < RightOrder; }
				return StableLess(Nodes[Left.TargetNode].Snapshot.Key.Value, Nodes[Right.TargetNode].Snapshot.Key.Value);
			}
		);
		return Edges;
	};
	for (const FSccState& Scc : Sccs)
	{
		if (Scc.Nodes.Num() == 1)
		{
			for (const int32 EdgeIndex : Nodes[Scc.Nodes[0]].ExecutionOut)
			{
				if (ExecutionEdges[EdgeIndex].TargetNode == Scc.Nodes[0]) { BackEdges.Add(EdgeIndex); }
			}
			continue;
		}
		const int32 SccIndex = Nodes[Scc.Nodes[0]].Scc;
		TArray<int32> Entries;
		for (const int32 NodeIndex : Scc.Nodes)
		{
			const bool bEntered = Nodes[NodeIndex].ExecutionIn.ContainsByPredicate(
				[this, SccIndex](const int32 EdgeIndex)
				{ return Nodes[ExecutionEdges[EdgeIndex].SourceNode].Scc != SccIndex; }
			);
			if (bEntered) { Entries.Add(NodeIndex); }
		}
		if (Entries.IsEmpty()) { Entries.Add(Scc.Nodes[0]); }
		TMap<int32, uint8> State;
		for (const int32 Entry : Entries)
		{
			if (State.Contains(Entry)) { continue; }
			TArray<TPair<int32, TArray<int32>>> Walk;
			State.Add(Entry, 1);
			Walk.Emplace(Entry, OutEdgesInOrder(Entry));
			while (!Walk.IsEmpty())
			{
				TPair<int32, TArray<int32>>& Top = Walk.Last();
				if (Top.Value.IsEmpty())
				{
					State.Add(Top.Key, 2);
					Walk.Pop(EAllowShrinking::No);
					continue;
				}
				const int32 EdgeIndex = Top.Value[0];
				Top.Value.RemoveAt(0, 1, EAllowShrinking::No);
				const int32 Target = ExecutionEdges[EdgeIndex].TargetNode;
				if (Nodes[Target].Scc != SccIndex) { continue; }
				const uint8* TargetState = State.Find(Target);
				if (TargetState == nullptr)
				{
					State.Add(Target, 1);
					Walk.Emplace(Target, OutEdgesInOrder(Target));
				}
				else if (*TargetState == 1) { BackEdges.Add(EdgeIndex); }
			}
		}
	}

	// Longest-path columns over the remaining edges, as RankExecutionSccs does for the condensation.
	TArray<TArray<int32>> Out;
	Out.SetNum(Nodes.Num());
	TArray<int32> InDegree;
	InDegree.Init(0, Nodes.Num());
	TArray<int32> NodeRanks;
	NodeRanks.Init(0, Nodes.Num());
	for (int32 EdgeIndex = 0; EdgeIndex < ExecutionEdges.Num(); ++EdgeIndex)
	{
		const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		if (BackEdges.Contains(EdgeIndex) || Edge.SourceNode == Edge.TargetNode) { continue; }
		if (!Out[Edge.SourceNode].Contains(Edge.TargetNode))
		{
			Out[Edge.SourceNode].Add(Edge.TargetNode);
			++InDegree[Edge.TargetNode];
		}
	}
	TArray<int32> Ready;
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (IsExecutionParticipant(Nodes[NodeIndex]) && InDegree[NodeIndex] == 0) { Ready.Add(NodeIndex); }
	}
	while (!Ready.IsEmpty())
	{
		Ready.Sort([this](const int32 A, const int32 B)
				   { return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value); });
		const int32 Source = Ready[0];
		Ready.RemoveAt(0, 1, EAllowShrinking::No);
		for (const int32 Target : Out[Source])
		{
			NodeRanks[Target] = FMath::Max(NodeRanks[Target], NodeRanks[Source] + 1);
			if (--InDegree[Target] == 0) { Ready.Add(Target); }
		}
	}
	if (Settings.bFloatingStartsBesideReader)
	{
		for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
		{
			const FNodeState& Node = Nodes[NodeIndex];
			const bool bEnteredFromOtherNode =
				Node.ExecutionIn.ContainsByPredicate([this, NodeIndex](const int32 EdgeIndex)
													 { return ExecutionEdges[EdgeIndex].SourceNode != NodeIndex; });
			if (!IsExecutionParticipant(Node) || Node.Scc == INDEX_NONE || Sccs[Node.Scc].Nodes.Num() != 1
				|| bEnteredFromOtherNode || Out[NodeIndex].IsEmpty())
			{
				continue;
			}
			const bool bHasExecInput = Node.Ports.ContainsByPredicate(
				[](const FPortState& Port)
				{
					return Port.Snapshot.Kind == EPortKind::Execution && Port.Snapshot.Direction == EPortDirection::Input;
				}
			);
			if (!bHasExecInput) { continue; }
			int32 Reader = TNumericLimits<int32>::Max();
			for (const int32 Target : Out[NodeIndex])
			{
				Reader = FMath::Min(Reader, NodeRanks[Target]);
			}
			NodeRanks[NodeIndex] = FMath::Max(NodeRanks[NodeIndex], Reader - 1);
		}
	}
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (IsExecutionParticipant(Nodes[NodeIndex])) { Nodes[NodeIndex].Rank = NodeRanks[NodeIndex]; }
	}
}

void FLayoutBuilder::BuildExecutionVertices()
{
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		FNodeState& Node = Nodes[NodeIndex];
		if (!IsExecutionParticipant(Node)) { continue; }
		FVertexState Vertex;
		Vertex.StableKey = FString::Printf(TEXT("N|%s"), *Node.Snapshot.Key.Value);
		Vertex.Size = Node.Snapshot.Size;
		Vertex.Node = NodeIndex;
		Vertex.Component = Node.Component;
		Vertex.Rank = Node.Rank;
		Vertex.OriginalPosition = Node.Snapshot.OriginalPosition;
		Vertex.bHasOriginalPosition = Node.Snapshot.bHasOriginalPosition;
		Node.Vertex = Vertices.Add(MoveTemp(Vertex));
	}

	for (int32 EdgeIndex = 0; EdgeIndex < ExecutionEdges.Num(); ++EdgeIndex)
	{
		FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		const int32 SourceVertex = Nodes[Edge.SourceNode].Vertex;
		const int32 TargetVertex = Nodes[Edge.TargetNode].Vertex;
		Edge.Chain.Add(SourceVertex);
		const int32 SourceRank = Vertices[SourceVertex].Rank;
		const int32 TargetRank = Vertices[TargetVertex].Rank;
		for (int32 Rank = SourceRank + 1; Rank < TargetRank; ++Rank)
		{
			FVertexState Virtual;
			Virtual.StableKey = FString::Printf(TEXT("V|%s|%08d"), *Edge.Snapshot.Key.Value, Rank);
			Virtual.bVirtual = true;
			Virtual.Component = Nodes[Edge.SourceNode].Component;
			Virtual.Rank = Rank;
			const FNodeSnapshot& SourceNode = Nodes[Edge.SourceNode].Snapshot;
			const FNodeSnapshot& TargetNode = Nodes[Edge.TargetNode].Snapshot;
			Virtual.bHasOriginalPosition = SourceNode.bHasOriginalPosition && TargetNode.bHasOriginalPosition;
			if (Virtual.bHasOriginalPosition)
			{
				const double Alpha = static_cast<double>(Rank - SourceRank)
								   / static_cast<double>(FMath::Max(1, TargetRank - SourceRank));
				Virtual.OriginalPosition = FMath::Lerp(SourceNode.OriginalPosition, TargetNode.OriginalPosition, Alpha);
			}
			Edge.Chain.Add(Vertices.Add(MoveTemp(Virtual)));
			++Plan.Statistics.VirtualNodeCount;
		}
		Edge.Chain.Add(TargetVertex);

		const FPortSnapshot& SourcePort = GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot;
		const FPortSnapshot& TargetPort = GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot;
		for (int32 ChainIndex = 0; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
		{
			FSegmentState Segment;
			Segment.ExecutionEdge = EdgeIndex;
			Segment.SourceVertex = Edge.Chain[ChainIndex];
			Segment.TargetVertex = Edge.Chain[ChainIndex + 1];
			Segment.SourcePortY = ChainIndex == 0 ? SourcePort.Offset.Y : 0.0;
			Segment.TargetPortY = ChainIndex + 2 == Edge.Chain.Num() ? TargetPort.Offset.Y : 0.0;
			Segment.SourcePortOrder = ChainIndex == 0 ? SourcePort.SemanticOrder : 0;
			Segment.TargetPortOrder = ChainIndex + 2 == Edge.Chain.Num() ? TargetPort.SemanticOrder : 0;
			const int32 SegmentIndex = Segments.Add(MoveTemp(Segment));
			Vertices[Segments[SegmentIndex].SourceVertex].OutSegments.Add(SegmentIndex);
			Vertices[Segments[SegmentIndex].TargetVertex].InSegments.Add(SegmentIndex);
		}
	}

	for (int32 VertexIndex = 0; VertexIndex < Vertices.Num(); ++VertexIndex)
	{
		Components[Vertices[VertexIndex].Component].Vertices.Add(VertexIndex);
	}
	for (FComponentState& Component : Components)
	{
		Component.Vertices.Sort([this](const int32 A, const int32 B)
								{ return StableLess(Vertices[A].StableKey, Vertices[B].StableKey); });
		BuildComponentLayers(Component);
	}
}

void FLayoutBuilder::BuildComponentLayers(FComponentState& Component)
{
	int32 MaximumRank = INDEX_NONE;
	for (const int32 VertexIndex : Component.Vertices)
	{
		MaximumRank = FMath::Max(MaximumRank, Vertices[VertexIndex].Rank);
	}
	Component.Layers.SetNum(MaximumRank + 1);
	for (const int32 VertexIndex : Component.Vertices)
	{
		Component.Layers[Vertices[VertexIndex].Rank].Add(VertexIndex);
	}
	for (TArray<int32>& Layer : Component.Layers)
	{
		Layer.Sort(
			[this](const int32 A, const int32 B)
			{
				return IsPreserveMode() ? AuthoredVertexLess(A, B)
										: StableLess(Vertices[A].StableKey, Vertices[B].StableKey);
			}
		);
		for (int32 Order = 0; Order < Layer.Num(); ++Order)
		{
			Vertices[Layer[Order]].Order = Order;
		}
	}
}

int32 FLayoutBuilder::FirstDownstreamVertex(const FExecutionEdgeState& Edge) const
{ return Edge.Chain.Num() > 1 ? Edge.Chain[1] : INDEX_NONE; }

void FLayoutBuilder::BuildBranchConstraints()
{
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		TArray<int32> Children;
		TSet<int32> SeenChildren;
		for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
		{
			const int32 Child = FirstDownstreamVertex(ExecutionEdges[EdgeIndex]);
			if (Child == INDEX_NONE || Vertices[Child].Rank != Nodes[NodeIndex].Rank + 1) { continue; }
			if (!SeenChildren.Contains(Child))
			{
				SeenChildren.Add(Child);
				Children.Add(Child);
			}
		}
		for (int32 Index = 0; Index + 1 < Children.Num(); ++Index)
		{
			if (Children[Index] != Children[Index + 1])
			{
				BranchConstraints.Add(
					FOrderConstraint{ Children[Index], Children[Index + 1], Nodes[NodeIndex].Snapshot.Key.Value }
				);
			}
		}
	}
}

void FLayoutBuilder::SortLayerByNeighbours(TArray<int32>& Layer, const bool bUseIncoming, const bool bMedianFirst)
{
	TMap<int32, FNeighbourMetric> Metrics;
	for (const int32 VertexIndex : Layer)
	{
		const FVertexState& Vertex = Vertices[VertexIndex];
		const TArray<int32>& SegmentIndices = bUseIncoming ? Vertex.InSegments : Vertex.OutSegments;
		TArray<double> Values;
		for (const int32 SegmentIndex : SegmentIndices)
		{
			const FSegmentState& Segment = Segments[SegmentIndex];
			const int32 Neighbour = bUseIncoming ? Segment.SourceVertex : Segment.TargetVertex;
			const int32 ExpectedRank = bUseIncoming ? Vertex.Rank - 1 : Vertex.Rank + 1;
			if (Vertices[Neighbour].Rank != ExpectedRank) { continue; }
			const int32 PortOrder = bUseIncoming ? Segment.TargetPortOrder : Segment.SourcePortOrder;
			Values.Add(static_cast<double>(Vertices[Neighbour].Order) + static_cast<double>(PortOrder) * 0.000001);
		}
		FNeighbourMetric Metric;
		Metric.PreviousOrder = Vertex.Order;
		Metric.bConnected = !Values.IsEmpty();
		if (Metric.bConnected)
		{
			double Sum = 0.0;
			for (const double Value : Values)
			{
				Sum += Value;
			}
			Metric.Barycenter = Sum / static_cast<double>(Values.Num());
			Metric.Median = Private::Median(MoveTemp(Values));
		}
		Metrics.Add(VertexIndex, Metric);
	}

	Layer.Sort(
		[this, &Metrics, bMedianFirst](const int32 A, const int32 B)
		{
			const FNeighbourMetric& Left = Metrics.FindChecked(A);
			const FNeighbourMetric& Right = Metrics.FindChecked(B);
			if (Left.bConnected != Right.bConnected) { return Left.bConnected; }
			const double LeftPrimary = bMedianFirst ? Left.Median : Left.Barycenter;
			const double RightPrimary = bMedianFirst ? Right.Median : Right.Barycenter;
			if (LeftPrimary != RightPrimary) { return LeftPrimary < RightPrimary; }
			const double LeftSecondary = bMedianFirst ? Left.Barycenter : Left.Median;
			const double RightSecondary = bMedianFirst ? Right.Barycenter : Right.Median;
			if (LeftSecondary != RightSecondary) { return LeftSecondary < RightSecondary; }
			if (Left.PreviousOrder != Right.PreviousOrder) { return Left.PreviousOrder < Right.PreviousOrder; }
			return StableLess(Vertices[A].StableKey, Vertices[B].StableKey);
		}
	);
	ApplyHardOrder(Layer);
}

void FLayoutBuilder::ApplyHardOrder(TArray<int32>& Layer)
{
	TMap<int32, int32> DesiredOrder;
	TMap<int32, int32> InDegree;
	TMap<int32, TArray<int32>> Out;
	for (int32 Index = 0; Index < Layer.Num(); ++Index)
	{
		DesiredOrder.Add(Layer[Index], Index);
		InDegree.Add(Layer[Index], 0);
	}
	for (const TArray<FOrderConstraint>* Set : { &BranchConstraints, &JoinLaneConstraints })
	{
		for (const FOrderConstraint& Constraint : *Set)
		{
			if (DesiredOrder.Contains(Constraint.Before) && DesiredOrder.Contains(Constraint.After))
			{
				Out.FindOrAdd(Constraint.Before).Add(Constraint.After);
				++InDegree.FindChecked(Constraint.After);
			}
		}
	}

	TArray<int32> Ready;
	for (const int32 VertexIndex : Layer)
	{
		if (InDegree.FindChecked(VertexIndex) == 0) { Ready.Add(VertexIndex); }
	}
	const auto SortReady = [this, &DesiredOrder](TArray<int32>& Values)
	{
		Values.Sort(
			[this, &DesiredOrder](const int32 A, const int32 B)
			{
				const int32 Left = DesiredOrder.FindChecked(A);
				const int32 Right = DesiredOrder.FindChecked(B);
				return Left == Right ? StableLess(Vertices[A].StableKey, Vertices[B].StableKey) : Left < Right;
			}
		);
	};

	TArray<int32> Ordered;
	while (!Ready.IsEmpty())
	{
		SortReady(Ready);
		const int32 VertexIndex = Ready[0];
		Ready.RemoveAt(0, 1, EAllowShrinking::No);
		Ordered.Add(VertexIndex);
		if (const TArray<int32>* Targets = Out.Find(VertexIndex))
		{
			for (const int32 Target : *Targets)
			{
				int32& TargetDegree = InDegree.FindChecked(Target);
				--TargetDegree;
				if (TargetDegree == 0) { Ready.Add(Target); }
			}
		}
	}

	if (Ordered.Num() != Layer.Num())
	{
		TArray<int32> Remaining;
		for (const int32 VertexIndex : Layer)
		{
			if (!Ordered.Contains(VertexIndex)) { Remaining.Add(VertexIndex); }
		}
		SortReady(Remaining);
		Ordered.Append(Remaining);
		if (!bReportedContradictoryBranchOrder)
		{
			bReportedContradictoryBranchOrder = true;
			AddDiagnostic(
				EDiagnosticSeverity::Warning,
				EDiagnosticCode::ContradictoryBranchOrder,
				Vertices[Remaining[0]].StableKey,
				TEXT("Branch-output order constraints conflict; the stable desired order broke the cycle.")
			);
		}
	}
	Layer = MoveTemp(Ordered);
	for (int32 Order = 0; Order < Layer.Num(); ++Order)
	{
		Vertices[Layer[Order]].Order = Order;
	}
}

void FLayoutBuilder::ApplyOrderingSweep(FComponentState& Component, const bool bDownward, const bool bMedianFirst)
{
	if (bDownward)
	{
		for (int32 Rank = 1; Rank < Component.Layers.Num(); ++Rank)
		{
			SortLayerByNeighbours(Component.Layers[Rank], true, bMedianFirst);
		}
		return;
	}
	for (int32 Rank = Component.Layers.Num() - 2; Rank >= 0; --Rank)
	{
		SortLayerByNeighbours(Component.Layers[Rank], false, bMedianFirst);
	}
}

int64 FLayoutBuilder::CountCrossingsBetweenRanks(const FComponentState& Component, const int32 LowerRank) const
{
	struct FCrossingSegment
	{
		uint64 SourceKey = 0;
		uint64 TargetKey = 0;
		int32 SegmentIndex = INDEX_NONE;
	};
	const auto EndpointKey = [](const int32 Order, const int32 PortOrder)
	{
		const uint32 BiasedOrder = static_cast<uint32>(Order) ^ 0x80000000U;
		const uint32 BiasedPort = static_cast<uint32>(PortOrder) ^ 0x80000000U;
		return static_cast<uint64>(BiasedOrder) << 32 | static_cast<uint64>(BiasedPort);
	};

	TArray<FCrossingSegment> RankSegments;
	for (const int32 VertexIndex : Component.Layers[LowerRank])
	{
		for (const int32 SegmentIndex : Vertices[VertexIndex].OutSegments)
		{
			const FSegmentState& Segment = Segments[SegmentIndex];
			if (Vertices[Segment.TargetVertex].Rank == LowerRank + 1)
			{
				RankSegments.Add(
					FCrossingSegment{
						EndpointKey(Vertices[Segment.SourceVertex].Order, Segment.SourcePortOrder),
						EndpointKey(Vertices[Segment.TargetVertex].Order, Segment.TargetPortOrder),
						SegmentIndex,
					}
				);
			}
		}
	}
	RankSegments.Sort(
		[](const FCrossingSegment& Left, const FCrossingSegment& Right)
		{
			if (Left.SourceKey != Right.SourceKey) { return Left.SourceKey < Right.SourceKey; }
			if (Left.TargetKey != Right.TargetKey) { return Left.TargetKey < Right.TargetKey; }
			return Left.SegmentIndex < Right.SegmentIndex;
		}
	);
	TArray<uint64> TargetKeys;
	TargetKeys.Reserve(RankSegments.Num());
	for (const FCrossingSegment& Segment : RankSegments)
	{
		TargetKeys.Add(Segment.TargetKey);
	}
	TargetKeys.Sort();
	for (int32 Index = TargetKeys.Num() - 1; Index > 0; --Index)
	{
		if (TargetKeys[Index] == TargetKeys[Index - 1]) { TargetKeys.RemoveAt(Index, 1, EAllowShrinking::No); }
	}
	TMap<uint64, int32> TargetIndices;
	for (int32 Index = 0; Index < TargetKeys.Num(); ++Index)
	{
		TargetIndices.Add(TargetKeys[Index], Index);
	}
	TArray<int64> FenwickTree;
	FenwickTree.Init(0, TargetKeys.Num() + 1);
	const auto PrefixCount = [&FenwickTree](const int32 TargetIndex)
	{
		int64 Count = 0;
		for (int32 TreeIndex = TargetIndex + 1; TreeIndex > 0; TreeIndex -= TreeIndex & -TreeIndex)
		{
			Count += FenwickTree[TreeIndex];
		}
		return Count;
	};
	const auto AddTarget = [&FenwickTree](const int32 TargetIndex)
	{
		for (int32 TreeIndex = TargetIndex + 1; TreeIndex < FenwickTree.Num(); TreeIndex += TreeIndex & -TreeIndex)
		{
			++FenwickTree[TreeIndex];
		}
	};

	int64 Crossings = 0;
	int64 PreviousSegmentCount = 0;
	for (int32 GroupBegin = 0; GroupBegin < RankSegments.Num();)
	{
		int32 GroupEnd = GroupBegin + 1;
		while (GroupEnd < RankSegments.Num() && RankSegments[GroupEnd].SourceKey == RankSegments[GroupBegin].SourceKey)
		{
			++GroupEnd;
		}
		for (int32 Index = GroupBegin; Index < GroupEnd; ++Index)
		{
			const int32 TargetIndex = TargetIndices.FindChecked(RankSegments[Index].TargetKey);
			Crossings += PreviousSegmentCount - PrefixCount(TargetIndex);
		}
		for (int32 Index = GroupBegin; Index < GroupEnd; ++Index)
		{
			AddTarget(TargetIndices.FindChecked(RankSegments[Index].TargetKey));
			++PreviousSegmentCount;
		}
		GroupBegin = GroupEnd;
	}
	return Crossings;
}

int64 FLayoutBuilder::CountCrossings(const FComponentState& Component) const
{
	int64 Crossings = 0;
	for (int32 Rank = 0; Rank + 1 < Component.Layers.Num(); ++Rank)
	{
		Crossings += CountCrossingsBetweenRanks(Component, Rank);
	}
	return Crossings;
}

bool FLayoutBuilder::LayerHonorsHardOrder(const TArray<int32>& Layer) const
{
	TMap<int32, int32> Position;
	for (int32 Index = 0; Index < Layer.Num(); ++Index)
	{
		Position.Add(Layer[Index], Index);
	}
	for (const TArray<FOrderConstraint>* Set : { &BranchConstraints, &JoinLaneConstraints })
	{
		for (const FOrderConstraint& Constraint : *Set)
		{
			const int32* Before = Position.Find(Constraint.Before);
			const int32* After = Position.Find(Constraint.After);
			if (Before != nullptr && After != nullptr && *Before >= *After) { return false; }
		}
	}
	return true;
}

void FLayoutBuilder::ImproveByAdjacentSwaps(FComponentState& Component, const bool bReverse, int32& RemainingEvaluationBudget)
{
	for (int32 LayerOffset = 0; LayerOffset < Component.Layers.Num(); ++LayerOffset)
	{
		const int32 Rank = bReverse ? Component.Layers.Num() - 1 - LayerOffset : LayerOffset;
		TArray<int32>& Layer = Component.Layers[Rank];
		if (Layer.Num() < 2) { continue; }
		for (int32 Offset = 0; Offset + 1 < Layer.Num(); ++Offset)
		{
			if (RemainingEvaluationBudget <= 0) { return; }
			--RemainingEvaluationBudget;
			const int32 Index = bReverse ? Layer.Num() - 2 - Offset : Offset;
			int64 Before = 0;
			if (Rank > 0) { Before += CountCrossingsBetweenRanks(Component, Rank - 1); }
			if (Rank + 1 < Component.Layers.Num()) { Before += CountCrossingsBetweenRanks(Component, Rank); }

			Swap(Layer[Index], Layer[Index + 1]);
			Vertices[Layer[Index]].Order = Index;
			Vertices[Layer[Index + 1]].Order = Index + 1;
			int64 After = Before;
			if (LayerHonorsHardOrder(Layer))
			{
				After = 0;
				if (Rank > 0) { After += CountCrossingsBetweenRanks(Component, Rank - 1); }
				if (Rank + 1 < Component.Layers.Num()) { After += CountCrossingsBetweenRanks(Component, Rank); }
			}
			if (After >= Before)
			{
				Swap(Layer[Index], Layer[Index + 1]);
				Vertices[Layer[Index]].Order = Index;
				Vertices[Layer[Index + 1]].Order = Index + 1;
			}
		}
	}
}

void FLayoutBuilder::OrderExecutionLayers()
{
	for (FComponentState& Component : Components)
	{
		if (Component.Layers.IsEmpty()) { continue; }
		for (TArray<int32>& Layer : Component.Layers)
		{
			ApplyHardOrder(Layer);
		}
		const int64 InitialCrossings = CountCrossings(Component);
		Plan.Statistics.InitialExecutionCrossings += InitialCrossings;
		int64 BestCrossings = InitialCrossings;
		TArray<TArray<int32>> BestLayers = Component.Layers;

		for (int32 Sweep = 0; Sweep < Settings.OrderingSweeps; ++Sweep)
		{
			const bool bMedianFirst = Sweep % 2 != 0;
			ApplyOrderingSweep(Component, true, bMedianFirst);
			ApplyOrderingSweep(Component, false, !bMedianFirst);
			const int64 Crossings = CountCrossings(Component);
			if (Crossings < BestCrossings)
			{
				BestCrossings = Crossings;
				BestLayers = Component.Layers;
			}
		}
		Component.Layers = MoveTemp(BestLayers);
		for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
		{
			for (int32 Order = 0; Order < Component.Layers[Rank].Num(); ++Order)
			{
				Vertices[Component.Layers[Rank][Order]].Order = Order;
			}
		}
		int32 RemainingEvaluationBudget = Settings.AdjacentSwapEvaluationBudget;
		for (int32 Pass = 0; Pass < Settings.AdjacentSwapPasses && RemainingEvaluationBudget > 0; ++Pass)
		{
			ImproveByAdjacentSwaps(Component, Pass % 2 != 0, RemainingEvaluationBudget);
		}
		if (Settings.AdjacentSwapPasses > 0 && RemainingEvaluationBudget == 0)
		{
			AddDiagnostic(
				EDiagnosticSeverity::Information,
				EDiagnosticCode::OrderingBudgetExhausted,
				Vertices[Component.Layers[0][0]].StableKey,
				TEXT("The deterministic adjacent-swap work budget was exhausted; the best completed ordering was retained.")
			);
		}
	}
}

void FLayoutBuilder::SelectAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& OutBlocks)
{
	TArray<int32> CandidateEdges;
	for (int32 EdgeIndex = 0; EdgeIndex < ExecutionEdges.Num(); ++EdgeIndex)
	{
		const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		if (Nodes[Edge.SourceNode].Component == Nodes[Component.Nodes[0]].Component
			&& Vertices[Edge.Chain.Last()].Rank > Vertices[Edge.Chain[0]].Rank && !JoinLaneHeads.Contains(Edge.TargetNode))
		{
			CandidateEdges.Add(EdgeIndex);
		}
	}
	CandidateEdges.Sort(
		[this](const int32 A, const int32 B)
		{
			const FExecutionEdgeState& Left = ExecutionEdges[A];
			const FExecutionEdgeState& Right = ExecutionEdges[B];
			// The spine output (both ends preferred) wins over an arm that only enters a first input.
			const auto Preference = [this](const FExecutionEdgeState& Edge)
			{
				if (Edge.Snapshot.bPreferredAlignment) { return 2; }
				return GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.bPreferredExecutionPort
							|| GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.bPreferredExecutionPort
						 ? 1
						 : 0;
			};
			const int32 LeftPreference = Preference(Left);
			const int32 RightPreference = Preference(Right);
			if (LeftPreference != RightPreference) { return LeftPreference > RightPreference; }
			if (UsesBranchSlices())
			{
				// A rejoining node stays straight with the earliest slice that reaches it.
				const TArray<int32>& LeftKey = Nodes[Left.SourceNode].SliceKey;
				const TArray<int32>& RightKey = Nodes[Right.SourceNode].SliceKey;
				if (SliceKeyLess(LeftKey, RightKey)) { return true; }
				if (SliceKeyLess(RightKey, LeftKey)) { return false; }
			}
			if (Left.EffectiveBranchOrder != Right.EffectiveBranchOrder)
			{
				return Left.EffectiveBranchOrder < Right.EffectiveBranchOrder;
			}
			return StableLess(Left.Snapshot.Key.Value, Right.Snapshot.Key.Value);
		}
	);

	TArray<int32> SelectedIncoming;
	TArray<int32> SelectedOutgoing;
	SelectedIncoming.Init(INDEX_NONE, Vertices.Num());
	SelectedOutgoing.Init(INDEX_NONE, Vertices.Num());
	for (const int32 EdgeIndex : CandidateEdges)
	{
		const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		bool bAvailable = true;
		for (int32 ChainIndex = 0; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
		{
			bAvailable &= SelectedOutgoing[Edge.Chain[ChainIndex]] == INDEX_NONE;
			bAvailable &= SelectedIncoming[Edge.Chain[ChainIndex + 1]] == INDEX_NONE;
		}
		if (!bAvailable) { continue; }
		for (int32 ChainIndex = 0; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
		{
			const int32 Source = Edge.Chain[ChainIndex];
			const int32 Target = Edge.Chain[ChainIndex + 1];
			for (const int32 SegmentIndex : Vertices[Source].OutSegments)
			{
				const FSegmentState& Segment = Segments[SegmentIndex];
				if (Segment.ExecutionEdge == EdgeIndex && Segment.TargetVertex == Target)
				{
					SelectedOutgoing[Source] = SegmentIndex;
					SelectedIncoming[Target] = SegmentIndex;
					break;
				}
			}
		}
	}
	if (UsesDocumentRule(Settings.bColumnEdgeRouteWaypoints))
	{
		// A long edge whose endpoints are claimed by straighter edges still keeps its virtual run on
		// one lane, so its column-edge reroutes form a single horizontal channel.
		for (const int32 EdgeIndex : CandidateEdges)
		{
			const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
			for (int32 ChainIndex = 1; ChainIndex + 2 < Edge.Chain.Num(); ++ChainIndex)
			{
				const int32 Source = Edge.Chain[ChainIndex];
				const int32 Target = Edge.Chain[ChainIndex + 1];
				if (SelectedOutgoing[Source] != INDEX_NONE || SelectedIncoming[Target] != INDEX_NONE) { continue; }
				for (const int32 SegmentIndex : Vertices[Source].OutSegments)
				{
					if (Segments[SegmentIndex].TargetVertex == Target)
					{
						SelectedOutgoing[Source] = SegmentIndex;
						SelectedIncoming[Target] = SegmentIndex;
						break;
					}
				}
			}
		}
	}

	TSet<int32> ComponentVertices;
	for (const int32 VertexIndex : Component.Vertices)
	{
		ComponentVertices.Add(VertexIndex);
	}
	TSet<int32> Visited;
	for (const int32 StartVertex : Component.Vertices)
	{
		if (SelectedIncoming[StartVertex] != INDEX_NONE || Visited.Contains(StartVertex)) { continue; }
		FAlignmentBlock Block;
		Block.StableKey = Vertices[StartVertex].StableKey;
		int32 VertexIndex = StartVertex;
		double RelativeY = 0.0;
		while (ComponentVertices.Contains(VertexIndex) && !Visited.Contains(VertexIndex))
		{
			Visited.Add(VertexIndex);
			Vertices[VertexIndex].RelativeY = RelativeY;
			Block.Vertices.Add(VertexIndex);
			const int32 SegmentIndex = SelectedOutgoing[VertexIndex];
			if (SegmentIndex == INDEX_NONE) { break; }
			const FSegmentState& Segment = Segments[SegmentIndex];
			RelativeY += Segment.SourcePortY - Segment.TargetPortY;
			VertexIndex = Segment.TargetVertex;
		}
		OutBlocks.Add(MoveTemp(Block));
	}
	for (const int32 VertexIndex : Component.Vertices)
	{
		if (!Visited.Contains(VertexIndex))
		{
			FAlignmentBlock Block;
			Block.StableKey = Vertices[VertexIndex].StableKey;
			Block.Vertices.Add(VertexIndex);
			Vertices[VertexIndex].RelativeY = 0.0;
			OutBlocks.Add(MoveTemp(Block));
		}
	}
	OutBlocks.Sort([](const FAlignmentBlock& A, const FAlignmentBlock& B)
				   { return StableLess(A.StableKey, B.StableKey); });
	for (int32 BlockIndex = 0; BlockIndex < OutBlocks.Num(); ++BlockIndex)
	{
		FAlignmentBlock& Block = OutBlocks[BlockIndex];
		double Desired = 0.0;
		for (const int32 VertexIndex : Block.Vertices)
		{
			Vertices[VertexIndex].AlignmentBlock = BlockIndex;
			const int32 Rank = Vertices[VertexIndex].Rank;
			const int32 Denominator = FMath::Max(1, Component.Layers[Rank].Num() - 1);
			Desired += static_cast<double>(Vertices[VertexIndex].Order) / static_cast<double>(Denominator);
		}
		Block.DesiredOrder = Desired / static_cast<double>(Block.Vertices.Num());
	}
}

void FLayoutBuilder::OrderAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks)
{
	TArray<TArray<int32>> Out;
	TArray<int32> InDegree;
	TSet<uint64> SeenPairs;
	const auto AddPair = [&Out, &InDegree, &SeenPairs](const int32 BeforeBlock, const int32 AfterBlock)
	{
		if (BeforeBlock == AfterBlock) { return; }
		const uint64 Pair = static_cast<uint64>(static_cast<uint32>(BeforeBlock)) << 32 | static_cast<uint32>(AfterBlock);
		if (!SeenPairs.Contains(Pair))
		{
			SeenPairs.Add(Pair);
			Out[BeforeBlock].Add(AfterBlock);
			++InDegree[AfterBlock];
		}
	};
	const auto BuildConstraints = [&](const bool bKeepLayerOrder)
	{
		Out.Reset();
		Out.SetNum(Blocks.Num());
		InDegree.Init(0, Blocks.Num());
		SeenPairs.Reset();
		for (const TArray<FOrderConstraint>* Set : { &BranchConstraints, &JoinLaneConstraints })
		{
			for (const FOrderConstraint& Constraint : *Set)
			{
				if (Vertices[Constraint.Before].Component != Nodes[Component.Nodes[0]].Component) { continue; }
				AddPair(Vertices[Constraint.Before].AlignmentBlock, Vertices[Constraint.After].AlignmentBlock);
			}
		}
		if (!bKeepLayerOrder) { return; }
		// Blocks keep the crossing-optimized order of every layer. Ordering long blocks by their mean
		// position alone can swap a side arm placed above the spine (R1) below it, add crossings,
		// and make PlaceExecutionLayers drop every alignment block, bending the spine.
		for (const TArray<int32>& Layer : Component.Layers)
		{
			for (int32 Order = 1; Order < Layer.Num(); ++Order)
			{
				AddPair(Vertices[Layer[Order - 1]].AlignmentBlock, Vertices[Layer[Order]].AlignmentBlock);
			}
		}
	};
	const auto IsAcyclic = [&]()
	{
		TArray<int32> Remaining = InDegree;
		TArray<int32> Stack;
		for (int32 BlockIndex = 0; BlockIndex < Blocks.Num(); ++BlockIndex)
		{
			if (Remaining[BlockIndex] == 0) { Stack.Add(BlockIndex); }
		}
		int32 Visited = 0;
		while (!Stack.IsEmpty())
		{
			const int32 BlockIndex = Stack.Pop(EAllowShrinking::No);
			++Visited;
			for (const int32 Target : Out[BlockIndex])
			{
				if (--Remaining[Target] == 0) { Stack.Add(Target); }
			}
		}
		return Visited == Blocks.Num();
	};
	BuildConstraints(!IsPreserveMode());
	if (!IsPreserveMode() && !IsAcyclic()) { BuildConstraints(false); }

	TArray<int32> Ready;
	for (int32 BlockIndex = 0; BlockIndex < Blocks.Num(); ++BlockIndex)
	{
		if (InDegree[BlockIndex] == 0) { Ready.Add(BlockIndex); }
	}
	const auto SortBlocks = [&Blocks](TArray<int32>& Values)
	{
		Values.Sort(
			[&Blocks](const int32 A, const int32 B)
			{
				if (Blocks[A].DesiredOrder != Blocks[B].DesiredOrder)
				{
					return Blocks[A].DesiredOrder < Blocks[B].DesiredOrder;
				}
				return StableLess(Blocks[A].StableKey, Blocks[B].StableKey);
			}
		);
	};

	TArray<int32> Ordered;
	while (!Ready.IsEmpty())
	{
		SortBlocks(Ready);
		const int32 BlockIndex = Ready[0];
		Ready.RemoveAt(0, 1, EAllowShrinking::No);
		Ordered.Add(BlockIndex);
		for (const int32 Target : Out[BlockIndex])
		{
			--InDegree[Target];
			if (InDegree[Target] == 0) { Ready.Add(Target); }
		}
	}
	if (Ordered.Num() != Blocks.Num())
	{
		TArray<int32> Remaining;
		for (int32 BlockIndex = 0; BlockIndex < Blocks.Num(); ++BlockIndex)
		{
			if (!Ordered.Contains(BlockIndex)) { Remaining.Add(BlockIndex); }
		}
		SortBlocks(Remaining);
		Ordered.Append(Remaining);
		if (!bReportedContradictoryBranchOrder)
		{
			bReportedContradictoryBranchOrder = true;
			AddDiagnostic(
				EDiagnosticSeverity::Warning,
				EDiagnosticCode::ContradictoryBranchOrder,
				Blocks[Remaining[0]].StableKey,
				TEXT("Alignment blocks make branch-output constraints contradictory; stable order broke the cycle.")
			);
		}
	}
	for (int32 GlobalOrder = 0; GlobalOrder < Ordered.Num(); ++GlobalOrder)
	{
		Blocks[Ordered[GlobalOrder]].GlobalOrder = GlobalOrder;
	}
	for (TArray<int32>& Layer : Component.Layers)
	{
		Layer.Sort(
			[this, &Blocks](const int32 A, const int32 B)
			{
				const int32 Left = Blocks[Vertices[A].AlignmentBlock].GlobalOrder;
				const int32 Right = Blocks[Vertices[B].AlignmentBlock].GlobalOrder;
				return Left == Right ? StableLess(Vertices[A].StableKey, Vertices[B].StableKey) : Left < Right;
			}
		);
		for (int32 Order = 0; Order < Layer.Num(); ++Order)
		{
			Vertices[Layer[Order]].Order = Order;
		}
	}
}

double FLayoutBuilder::MeasurePureInputCorridor(const int32 NodeIndex, TSet<int32>& Visiting) const
{
	if (Visiting.Contains(NodeIndex)) { return 0.0; }
	Visiting.Add(NodeIndex);
	double Width = 0.0;
	const double ProviderGap = IsPreserveMode() ? FMath::Max(Settings.PureNodeHorizontalSpacing, LayoutCell())
												: Settings.PureNodeHorizontalSpacing;
	for (const int32 EdgeIndex : Nodes[NodeIndex].DataIn)
	{
		const int32 ProviderIndex = DataEdges[EdgeIndex].SourceNode;
		const FNodeState& Provider = Nodes[ProviderIndex];
		if (Provider.Component != Nodes[NodeIndex].Component || IsExecutionParticipant(Provider)) { continue; }
		const double Candidate = Provider.Snapshot.Size.X + ProviderGap + MeasurePureInputCorridor(ProviderIndex, Visiting);
		Width = FMath::Max(Width, Candidate);
	}
	Visiting.Remove(NodeIndex);
	return Width;
}

void FLayoutBuilder::BuildInputStacks()
{
	if (!UsesInputStacks()) { return; }
	const auto IsStackedInput = [this](const FNodeState& Node)
	{ return Node.Snapshot.bIsPure && !IsExecutionParticipant(Node); };
	const auto EarlierExecution = [this](const int32 A, const int32 B)
	{
		const auto OrderOf = [this](const FNodeState& Node)
		{ return Node.Vertex != INDEX_NONE ? Vertices[Node.Vertex].Order : MAX_int32; };
		if (Nodes[A].Rank != Nodes[B].Rank) { return Nodes[A].Rank < Nodes[B].Rank; }
		if (OrderOf(Nodes[A]) != OrderOf(Nodes[B])) { return OrderOf(Nodes[A]) < OrderOf(Nodes[B]); }
		return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value);
	};
	const auto PortOrderInto = [this](const int32 Source, const int32 Target)
	{
		int32 Order = MAX_int32;
		for (const int32 EdgeIndex : Nodes[Source].DataOut)
		{
			const FDataEdgeState& Edge = DataEdges[EdgeIndex];
			if (Edge.TargetNode == Target)
			{
				Order = FMath::Min(Order, GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.SemanticOrder);
			}
		}
		return Order;
	};

	// An input stacks with its earliest execution reader, direct or through other inputs (R6), so a
	// shared value reads from the start of its first use. Earliest[N] is that reader and Distance[N]
	// the data hops to it; N stacks below a reader one hop closer, so owner chains end at Earliest[N]
	// and cannot cycle. The minimum over the reachable set does not depend on visiting order.
	TArray<int32> Earliest;
	TArray<int32> Distance;
	Earliest.Init(INDEX_NONE, Nodes.Num());
	Distance.Init(MAX_int32, Nodes.Num());
	const auto IsCloser =
		[&EarlierExecution](const int32 Reader, const int32 Hops, const int32 BestReader, const int32 BestHops)
	{
		if (BestReader == INDEX_NONE) { return true; }
		if (Reader != BestReader) { return EarlierExecution(Reader, BestReader); }
		return Hops < BestHops;
	};
	const auto SameComponentTarget = [this](const int32 NodeIndex, const int32 EdgeIndex)
	{
		const int32 Target = DataEdges[EdgeIndex].TargetNode;
		return Target != NodeIndex && Nodes[Target].Component == Nodes[NodeIndex].Component ? Target : INDEX_NONE;
	};
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		Nodes[NodeIndex].StackOwner = INDEX_NONE;
		Nodes[NodeIndex].StackChildren.Reset();
		if (!IsStackedInput(Nodes[NodeIndex])) { continue; }
		for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
		{
			const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
			if (Target != INDEX_NONE && IsExecutionParticipant(Nodes[Target])
				&& IsCloser(Target, 1, Earliest[NodeIndex], Distance[NodeIndex]))
			{
				Earliest[NodeIndex] = Target;
				Distance[NodeIndex] = 1;
			}
		}
	}
	for (bool bChanged = true; bChanged;)
	{
		bChanged = false;
		for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
		{
			if (!IsStackedInput(Nodes[NodeIndex])) { continue; }
			for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
			{
				const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
				if (Target == INDEX_NONE || !IsStackedInput(Nodes[Target]) || Earliest[Target] == INDEX_NONE)
				{
					continue;
				}
				if (IsCloser(Earliest[Target], Distance[Target] + 1, Earliest[NodeIndex], Distance[NodeIndex]))
				{
					Earliest[NodeIndex] = Earliest[Target];
					Distance[NodeIndex] = Distance[Target] + 1;
					bChanged = true;
				}
			}
		}
	}
	TArray<int32> PureOnly;
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (!IsStackedInput(Nodes[NodeIndex])) { continue; }
		if (Earliest[NodeIndex] == INDEX_NONE)
		{
			PureOnly.Add(NodeIndex);
			continue;
		}
		if (Distance[NodeIndex] == 1)
		{
			Nodes[NodeIndex].StackOwner = Earliest[NodeIndex];
			continue;
		}
		// Ties between readers one hop closer: lower pin order into the reader, then stable key.
		int32 Best = INDEX_NONE;
		int32 BestPort = MAX_int32;
		for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
		{
			const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
			if (Target == INDEX_NONE || !IsStackedInput(Nodes[Target]) || Earliest[Target] != Earliest[NodeIndex]
				|| Distance[Target] != Distance[NodeIndex] - 1)
			{
				continue;
			}
			const int32 Port = PortOrderInto(NodeIndex, Target);
			if (Best == INDEX_NONE || Port < BestPort
				|| (Port == BestPort && StableLess(Nodes[Target].Snapshot.Key.Value, Nodes[Best].Snapshot.Key.Value)))
			{
				Best = Target;
				BestPort = Port;
			}
		}
		Nodes[NodeIndex].StackOwner = Best;
	}
	PureOnly.Sort([this](const int32 A, const int32 B)
				  { return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value); });
	for (const int32 NodeIndex : PureOnly)
	{
		FNodeState& Node = Nodes[NodeIndex];
		int32 Best = INDEX_NONE;
		for (const int32 EdgeIndex : Node.DataOut)
		{
			const int32 Target = DataEdges[EdgeIndex].TargetNode;
			if (Target == NodeIndex || Nodes[Target].Component != Node.Component || !IsStackedInput(Nodes[Target]))
			{
				continue;
			}
			bool bCycle = false;
			for (int32 Step = 0, Current = Target; Current != INDEX_NONE && Step < Nodes.Num(); ++Step)
			{
				bCycle |= Current == NodeIndex;
				Current = Nodes[Current].StackOwner;
			}
			if (bCycle) { continue; }
			if (Best == INDEX_NONE || StableLess(Nodes[Target].Snapshot.Key.Value, Nodes[Best].Snapshot.Key.Value))
			{
				Best = Target;
			}
		}
		Node.StackOwner = Best;
	}
	if (UsesDocumentRule(Settings.bSharedInputsAtFork) && UsesBranchSlices())
	{
		// The fork of an input: the branching node whose slices hold every execution reader it reaches.
		TArray<int32> Fork;
		Fork.Init(INDEX_NONE, Nodes.Num());
		for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
		{
			if (!IsStackedInput(Nodes[NodeIndex]) || Earliest[NodeIndex] == INDEX_NONE) { continue; }
			TArray<int32> Readers;
			TArray<int32> Pending{ NodeIndex };
			TSet<int32> Seen{ NodeIndex };
			while (!Pending.IsEmpty())
			{
				const int32 Current = Pending.Pop(EAllowShrinking::No);
				for (const int32 EdgeIndex : Nodes[Current].DataOut)
				{
					const int32 Target = SameComponentTarget(Current, EdgeIndex);
					if (Target == INDEX_NONE || Seen.Contains(Target)) { continue; }
					Seen.Add(Target);
					if (IsExecutionParticipant(Nodes[Target])) { Readers.Add(Target); }
					else if (IsStackedInput(Nodes[Target])) { Pending.Add(Target); }
				}
			}
			if (Readers.Num() < 2) { continue; }
			TArray<int32> Prefix = Nodes[Readers[0]].SliceKey;
			int32 FirstRank = MAX_int32;
			for (const int32 Reader : Readers)
			{
				const TArray<int32>& Key = Nodes[Reader].SliceKey;
				int32 Common = 0;
				while (Common < Prefix.Num() && Common < Key.Num() && Prefix[Common] == Key[Common])
				{
					++Common;
				}
				Prefix.SetNum(Common);
				FirstRank = FMath::Min(FirstRank, Nodes[Reader].Rank);
			}
			if (Prefix.IsEmpty()
				|| Readers.ContainsByPredicate([this, &Prefix](const int32 Reader)
											   { return Nodes[Reader].SliceKey == Prefix; }))
			{
				continue;
			}
			int32 Best = INDEX_NONE;
			for (const int32 Candidate : Components[Nodes[NodeIndex].Component].Nodes)
			{
				const FNodeState& Node = Nodes[Candidate];
				if (!IsExecutionParticipant(Node) || Node.SliceKey != Prefix || Node.Rank >= FirstRank) { continue; }
				if (Best == INDEX_NONE || Node.Rank > Nodes[Best].Rank
					|| (Node.Rank == Nodes[Best].Rank
						&& StableLess(Node.Snapshot.Key.Value, Nodes[Best].Snapshot.Key.Value)))
				{
					Best = Candidate;
				}
			}
			Fork[NodeIndex] = Best;
		}
		// The top of an owner chain moves; inputs that feed it stay stacked on it.
		TArray<int32> Owners;
		for (const FNodeState& Node : Nodes)
		{
			Owners.Add(Node.StackOwner);
		}
		for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
		{
			const int32 Owner = Owners[NodeIndex];
			if (Fork[NodeIndex] == INDEX_NONE
				|| (Owner != INDEX_NONE && !IsExecutionParticipant(Nodes[Owner]) && Fork[Owner] != INDEX_NONE))
			{
				continue;
			}
			Nodes[NodeIndex].StackOwner = Fork[NodeIndex];
		}
	}
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (Nodes[NodeIndex].StackOwner != INDEX_NONE)
		{
			Nodes[Nodes[NodeIndex].StackOwner].StackChildren.Add(NodeIndex);
		}
	}
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		Nodes[NodeIndex].StackChildren.Sort(
			[this, NodeIndex, &PortOrderInto](const int32 A, const int32 B)
			{
				const int32 Left = PortOrderInto(A, NodeIndex);
				const int32 Right = PortOrderInto(B, NodeIndex);
				return Left != Right ? Left < Right : StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value);
			}
		);
	}

	// Every stack is laid out below its own node first. A column is as wide as its widest node or
	// input stack, and an execution node's stacks may use that whole width before wrapping.
	for (FComponentState& Component : Components)
	{
		for (const TArray<int32>& Layer : Component.Layers)
		{
			double ColumnWidth = 0.0;
			for (const int32 VertexIndex : Layer)
			{
				const FVertexState& Vertex = Vertices[VertexIndex];
				ColumnWidth = FMath::Max(ColumnWidth, Vertex.Size.X);
				if (Vertex.bVirtual) { continue; }
				for (const int32 Child : Nodes[Vertex.Node].StackChildren)
				{
					ColumnWidth = FMath::Max(ColumnWidth, LayoutStackNaturally(Child).X);
				}
			}
			for (const int32 VertexIndex : Layer)
			{
				FVertexState& Vertex = Vertices[VertexIndex];
				if (Vertex.bVirtual || Nodes[Vertex.Node].StackChildren.IsEmpty()) { continue; }
				const FVector2D Block = PackStackChildren(Vertex.Node, ColumnWidth);
				Nodes[Vertex.Node].StackBlock = Block;
				Vertex.Above = Nodes[Vertex.Node].StackAbove;
				Vertex.Size = FVector2D{ Block.X, Block.Y - Vertex.Above };
			}
		}
	}
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(Nodes[NodeIndex]) && Nodes[NodeIndex].StackOwner == INDEX_NONE)
		{
			(void)LayoutStackNaturally(NodeIndex);
		}
	}
}

FVector2D FLayoutBuilder::LayoutStackNaturally(const int32 NodeIndex)
{
	double RowWidth = Nodes[NodeIndex].Snapshot.Size.X;
	for (const int32 Child : Nodes[NodeIndex].StackChildren)
	{
		RowWidth = FMath::Max(RowWidth, LayoutStackNaturally(Child).X);
	}
	Nodes[NodeIndex].StackBlock = PackStackChildren(NodeIndex, RowWidth);
	return Nodes[NodeIndex].StackBlock;
}

bool FLayoutBuilder::FeedsSelfTarget(const int32 Source, const int32 Target) const
{
	for (const int32 EdgeIndex : Nodes[Source].DataOut)
	{
		const FDataEdgeState& Edge = DataEdges[EdgeIndex];
		if (Edge.TargetNode == Target && GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.bSelfTarget)
		{
			return true;
		}
	}
	return false;
}

bool FLayoutBuilder::StacksAbove(const int32 NodeIndex) const
{
	// The stack root splits its inputs: the Target input goes above, the rest below. Every deeper
	// input keeps the direction of the input it feeds, so a chain reads in one direction.
	const int32 Owner = Nodes[NodeIndex].StackOwner;
	if (Owner == INDEX_NONE) { return false; }
	return Nodes[Owner].StackOwner == INDEX_NONE ? FeedsSelfTarget(NodeIndex, Owner) : StacksAbove(Owner);
}

bool FLayoutBuilder::GrowsInputsLeft(const int32 NodeIndex) const
{
	const bool bByDepth = UsesDocumentRule(Settings.DeepInputsGrowLeftMinDepth > 0);
	const bool bByWidth = UsesDocumentRule(Settings.WideInputsGrowLeftMinInputs > 0)
					   && Nodes[NodeIndex].StackChildren.Num() >= FMath::Max(2, Settings.WideInputsGrowLeftMinInputs);
	if ((!bByDepth && !bByWidth) || Nodes[NodeIndex].StackOwner == INDEX_NONE) { return false; }
	// Only stacks under an execution reader: its column makes room for them. Pure-only islands keep I2.
	int32 Root = NodeIndex;
	for (int32 Step = 0; Nodes[Root].StackOwner != INDEX_NONE && Step < Nodes.Num(); ++Step)
	{
		Root = Nodes[Root].StackOwner;
	}
	if (!IsExecutionParticipant(Nodes[Root])) { return false; }
	if (bByWidth) { return true; }
	// Levels of stacked inputs below the reader. Owner chains end at the reader, so this terminates.
	TFunction<int32(int32)> Levels;
	Levels = [this, &Levels](const int32 Index)
	{
		int32 Deepest = 0;
		for (const int32 Child : Nodes[Index].StackChildren)
		{
			Deepest = FMath::Max(Deepest, 1 + Levels(Child));
		}
		return Deepest;
	};
	return Levels(Root) >= FMath::Max(2, Settings.DeepInputsGrowLeftMinDepth);
}

FVector2D FLayoutBuilder::PackStackChildrenLeft(const int32 NodeIndex)
{
	// The inputs of a stacked input form a column to its left in pin order: the first top-aligned with
	// it, each next one on the first grid line at least one microgrid below the previous one's block.
	const double Microgrid = StackMicrogrid();
	const double Cell = LayoutCell();
	FNodeState& Node = Nodes[NodeIndex];
	// Beside a reader's own input the gap is a cell: the wires of the inputs below it loop up through it.
	// So is it when a wire from outside this column also feeds the input: it needs a channel to its pin.
	bool bOutsideWire = false;
	if (Settings.bLeftInputsAlignToPins)
	{
		for (const int32 EdgeIndex : Node.DataIn)
		{
			bOutsideWire |= Nodes[DataEdges[EdgeIndex].SourceNode].StackOwner != NodeIndex;
		}
	}
	const double Gap = IsExecutionParticipant(Nodes[Node.StackOwner]) || bOutsideWire ? Cell : Microgrid;
	// Aligned: the input's top that puts its output pin level with the first pin it feeds here.
	const auto AlignedTop = [this, NodeIndex](const int32 Child) -> TOptional<double>
	{
		TOptional<double> Top;
		int32 BestOrder = MAX_int32;
		for (const int32 EdgeIndex : Nodes[Child].DataOut)
		{
			const FDataEdgeState& Edge = DataEdges[EdgeIndex];
			if (Edge.TargetNode != NodeIndex) { continue; }
			const FPortSnapshot& Target = GetPort(NodeIndex, Edge.TargetPort).Snapshot;
			if (Target.SemanticOrder < BestOrder)
			{
				BestOrder = Target.SemanticOrder;
				Top = Target.Offset.Y - GetPort(Child, Edge.SourcePort).Snapshot.Offset.Y;
			}
		}
		return Top;
	};
	const bool bAlign = Settings.bLeftInputsAlignToPins;
	double Bottom = Node.Snapshot.Size.Y;
	double Y = 0.0;
	for (const int32 Child : Node.StackChildren)
	{
		FNodeState& Input = Nodes[Child];
		const double OffsetX = -SnapUp(Input.Snapshot.Size.X + Gap, Microgrid);
		double BlockTop = Y;
		if (bAlign)
		{
			if (const TOptional<double> Top = AlignedTop(Child))
			{
				BlockTop = FMath::Max(Y, SnapNearest(*Top - Input.StackAbove, Microgrid));
			}
		}
		Input.StackOffset = FVector2D{ OffsetX, BlockTop + Input.StackAbove };
		Node.StackLeft = FMath::Max(Node.StackLeft, -OffsetX + Input.StackLeft);
		Bottom = FMath::Max(Bottom, BlockTop + Input.StackBlock.Y);
		Y = bAlign ? SnapUp(BlockTop + Input.StackBlock.Y + Microgrid, Microgrid)
				   : SnapUp(BlockTop + Input.StackBlock.Y + Microgrid, Cell);
	}
	Node.StackAbove = 0.0;
	return FVector2D{ Node.Snapshot.Size.X, Bottom };
}

FVector2D FLayoutBuilder::PackStackChildren(const int32 NodeIndex, const double RowWidth)
{
	Nodes[NodeIndex].StackLeft = 0.0;
	if (GrowsInputsLeft(NodeIndex) && !Nodes[NodeIndex].StackChildren.IsEmpty())
	{
		return PackStackChildrenLeft(NodeIndex);
	}
	// Rows are measured from the node's top-left and packed in pin order, nearest the node first;
	// inputs in a row are one microgrid apart on the microgrid. A row below starts on the first grid
	// line at least one microgrid below what is above it; a row above has its top on the last grid
	// line that leaves it at least one microgrid above what is below it.
	const double Microgrid = StackMicrogrid();
	const double Cell = LayoutCell();
	FNodeState& Node = Nodes[NodeIndex];
	double Width = Node.Snapshot.Size.X;
	double Top = 0.0;
	double Bottom = Node.Snapshot.Size.Y;
	TArray<int32> Row;
	bool bRowAbove = false;
	const auto FlushRow = [this, NodeIndex, &Row, &bRowAbove, &Top, &Bottom, &Width, Microgrid, Cell]()
	{
		if (Row.IsEmpty()) { return; }
		double Height = 0.0;
		for (const int32 Child : Row)
		{
			Height = FMath::Max(Height, Nodes[Child].StackBlock.Y);
		}
		const double RowTop = bRowAbove ? SnapDown(Top - Microgrid - Height, Cell) : SnapUp(Bottom + Microgrid, Cell);
		double X = 0.0;
		for (const int32 Child : Row)
		{
			const FVector2D ChildBlock = Nodes[Child].StackBlock;
			Nodes[Child].StackOffset = FVector2D{ X, RowTop + Nodes[Child].StackAbove };
			Nodes[NodeIndex].StackLeft = FMath::Max(Nodes[NodeIndex].StackLeft, Nodes[Child].StackLeft - X);
			Width = FMath::Max(Width, X + ChildBlock.X);
			X = SnapUp(X + ChildBlock.X + Microgrid, Microgrid);
		}
		if (bRowAbove) { Top = RowTop; }
		else
		{
			Bottom = RowTop + Height;
		}
		Row.Reset();
	};
	for (const bool bAbove : { true, false })
	{
		bRowAbove = bAbove;
		double X = 0.0;
		for (const int32 Child : Node.StackChildren)
		{
			if (StacksAbove(Child) != bAbove) { continue; }
			const double ChildWidth = Nodes[Child].StackBlock.X;
			// An input whose own inputs grow left takes a row alone, at the row's left edge.
			const bool bAlone = Nodes[Child].StackLeft > 0.0;
			if (X > 0.0 && (bAlone || X + ChildWidth > RowWidth + UE_DOUBLE_KINDA_SMALL_NUMBER))
			{
				FlushRow();
				X = 0.0;
			}
			Row.Add(Child);
			X = SnapUp(X + ChildWidth + Microgrid, Microgrid);
			if (bAlone)
			{
				FlushRow();
				X = 0.0;
			}
		}
		FlushRow();
	}
	Node.StackAbove = -Top;
	return FVector2D{ Width, Bottom - Top };
}

void FLayoutBuilder::PlaceStackChildren(const int32 NodeIndex)
{
	for (const int32 Child : Nodes[NodeIndex].StackChildren)
	{
		FNodeState& Input = Nodes[Child];
		Input.Position = Nodes[NodeIndex].Position + Input.StackOffset;
		Input.ProviderAnchor = NodeIndex;
		Input.bPlaced = true;
		PlaceStackChildren(Child);
	}
}

void FLayoutBuilder::PositionRankColumns(FComponentState& Component)
{
	TArray<double> RankWidths;
	TArray<double> RankInputCorridors;
	TArray<TArray<double>> AuthoredRankPositions;
	RankWidths.Init(0.0, Component.Layers.Num());
	RankInputCorridors.Init(0.0, Component.Layers.Num());
	AuthoredRankPositions.SetNum(Component.Layers.Num());
	for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
	{
		for (const int32 VertexIndex : Component.Layers[Rank])
		{
			const FVertexState& Vertex = Vertices[VertexIndex];
			RankWidths[Rank] = FMath::Max(RankWidths[Rank], Vertex.Size.X);
			if (UsesDocumentRule(Settings.DeepInputsGrowLeftMinDepth > 0 || Settings.WideInputsGrowLeftMinInputs > 0)
				&& !Vertex.bVirtual)
			{
				RankInputCorridors[Rank] = FMath::Max(RankInputCorridors[Rank], Nodes[Vertex.Node].StackLeft);
			}
			if (IsPreserveMode())
			{
				if (!Vertex.bVirtual)
				{
					TSet<int32> Visiting;
					RankInputCorridors[Rank] =
						FMath::Max(RankInputCorridors[Rank], MeasurePureInputCorridor(Vertex.Node, Visiting));
				}
				if (Component.bHasAuthoredAnchor && Vertex.bHasOriginalPosition)
				{
					AuthoredRankPositions[Rank].Add(Vertex.OriginalPosition.X);
				}
			}
		}
	}
	double X = 0.0;
	const double ColumnGrid = LayoutCell();
	const double MinimumGap = FMath::Max(Settings.HorizontalSpacing, LayoutCell());
	for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
	{
		if (Rank > 0)
		{
			double ColumnDelta = RankWidths[Rank - 1] + MinimumGap + RankInputCorridors[Rank];
			if (!IsPreserveMode() && RankInputCorridors[Rank] > 0.0)
			{
				ColumnDelta += Settings.LeftInputsExtraGapCells * LayoutCell();
			}
			if (IsPreserveMode() && !AuthoredRankPositions[Rank - 1].IsEmpty() && !AuthoredRankPositions[Rank].IsEmpty())
			{
				// Preserve a generous authored statement column. A rank only moves right when
				// the widest previous node, its provider corridor, or the configured gutter
				// requires expansion; preservation mode never compacts a clean authored gap.
				// Measure each adjacent authored delta independently so expanding an earlier
				// cramped column propagates right without consuming a later generous gap. The
				// absolute positions also keep root-column clustering from changing the delta.
				const double AuthoredDelta = Median(AuthoredRankPositions[Rank]) - Median(AuthoredRankPositions[Rank - 1]);
				ColumnDelta = FMath::Max(ColumnDelta, SnapUp(AuthoredDelta, LayoutCell()));
			}
			X = SnapUp(X + ColumnDelta, ColumnGrid);
		}
		for (const int32 VertexIndex : Component.Layers[Rank])
		{
			Vertices[VertexIndex].Position.X = X;
		}
	}
}

void FLayoutBuilder::PositionAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks)
{
	TArray<int32> BlocksByOrder;
	for (int32 BlockIndex = 0; BlockIndex < Blocks.Num(); ++BlockIndex)
	{
		BlocksByOrder.Add(BlockIndex);
	}
	BlocksByOrder.Sort([&Blocks](const int32 A, const int32 B) { return Blocks[A].GlobalOrder < Blocks[B].GlobalOrder; });
	const double Clearance = FMath::Max(Settings.VerticalSpacing, Settings.CollisionClearance);
	for (const int32 BlockIndex : BlocksByOrder)
	{
		FAlignmentBlock& Block = Blocks[BlockIndex];
		double BaseY = 0.0;
		if (IsPreserveMode() && Component.bHasAuthoredAnchor)
		{
			TArray<double> AuthoredBases;
			for (const int32 VertexIndex : Block.Vertices)
			{
				const FVertexState& Vertex = Vertices[VertexIndex];
				if (Vertex.bHasOriginalPosition)
				{
					AuthoredBases.Add(Vertex.OriginalPosition.Y - Component.AuthoredAnchor.Y - Vertex.RelativeY);
				}
			}
			if (!AuthoredBases.IsEmpty()) { BaseY = Median(MoveTemp(AuthoredBases)); }
		}
		for (const int32 VertexIndex : Block.Vertices)
		{
			const double Above = Vertices[VertexIndex].Above;
			if (!IsPreserveMode()) { BaseY = FMath::Max(BaseY, Above - Vertices[VertexIndex].RelativeY); }
			const int32 Rank = Vertices[VertexIndex].Rank;
			const int32 Order = Vertices[VertexIndex].Order;
			if (Order == 0) { continue; }
			const int32 PreviousVertex = Component.Layers[Rank][Order - 1];
			const int32 PreviousBlockIndex = Vertices[PreviousVertex].AlignmentBlock;
			if (PreviousBlockIndex == BlockIndex) { continue; }
			const FAlignmentBlock& PreviousBlock = Blocks[PreviousBlockIndex];
			const double PreviousBottom = PreviousBlock.BaseY + Vertices[PreviousVertex].RelativeY
										+ Vertices[PreviousVertex].Size.Y;
			BaseY = FMath::Max(BaseY, PreviousBottom + Clearance + Above - Vertices[VertexIndex].RelativeY);

			for (const FOrderConstraint& Constraint : BranchConstraints)
			{
				if (Constraint.After != VertexIndex) { continue; }
				const int32 BeforeBlockIndex = Vertices[Constraint.Before].AlignmentBlock;
				if (BeforeBlockIndex == BlockIndex || Blocks[BeforeBlockIndex].GlobalOrder >= Block.GlobalOrder)
				{
					continue;
				}
				const FAlignmentBlock& BeforeBlock = Blocks[BeforeBlockIndex];
				const double BeforeBottom = BeforeBlock.BaseY + Vertices[Constraint.Before].RelativeY
										  + Vertices[Constraint.Before].Size.Y;
				BaseY = FMath::Max(
					BaseY, BeforeBottom + Clearance + Settings.BranchSpacing + Above - Vertices[VertexIndex].RelativeY
				);
			}
		}
		const double BlockGrid = LayoutCell();
		Block.BaseY = IsGridEnabled() ? SnapUp(BaseY, BlockGrid) : BaseY;
		for (const int32 VertexIndex : Block.Vertices)
		{
			double Y = Block.BaseY + Vertices[VertexIndex].RelativeY;
			if (!IsHybridGrid() && IsGridEnabled()) { Y = SnapUp(Y, GridY()); }
			Vertices[VertexIndex].Position.Y = Y;
			if (!Vertices[VertexIndex].bVirtual)
			{
				FNodeState& Node = Nodes[Vertices[VertexIndex].Node];
				Node.Position = Vertices[VertexIndex].Position;
				Node.Order = Vertices[VertexIndex].Order;
				Node.bPlaced = true;
			}
		}
	}
}

void FLayoutBuilder::PlaceExecutionLayers()
{
	Plan.Statistics.FinalExecutionCrossings = 0;
	for (FComponentState& Component : Components)
	{
		if (Component.Layers.IsEmpty()) { continue; }
		const TArray<TArray<int32>> CrossingOptimizedLayers = Component.Layers;
		const int64 CrossingOptimizedCount = CountCrossings(Component);
		TArray<FAlignmentBlock> Blocks;
		SelectAlignmentBlocks(Component, Blocks);
		OrderAlignmentBlocks(Component, Blocks);
		if (!IsPreserveMode() && CountCrossings(Component) > CrossingOptimizedCount)
		{
			// Alignment is a secondary objective. If block coalescing damages the saved crossing
			// optimum, fall back to singleton blocks while preserving the exact layer order.
			Component.Layers = CrossingOptimizedLayers;
			Blocks.Reset();
			for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
			{
				for (int32 Order = 0; Order < Component.Layers[Rank].Num(); ++Order)
				{
					const int32 VertexIndex = Component.Layers[Rank][Order];
					Vertices[VertexIndex].Order = Order;
					Vertices[VertexIndex].RelativeY = 0.0;
					Vertices[VertexIndex].AlignmentBlock = Blocks.Num();
					FAlignmentBlock& Block = Blocks.AddDefaulted_GetRef();
					Block.Vertices.Add(VertexIndex);
					Block.StableKey = Vertices[VertexIndex].StableKey;
					Block.DesiredOrder = static_cast<double>(Order);
					Block.GlobalOrder = Order * Component.Layers.Num() + Rank;
				}
			}
			AddDiagnostic(
				EDiagnosticSeverity::Information,
				EDiagnosticCode::AlignmentRejectedCrossings,
				Vertices[Component.Layers[0][0]].StableKey,
				TEXT("Execution alignment blocks were relaxed because they would increase wire crossings.")
			);
		}
		PositionRankColumns(Component);
		PositionAlignmentBlocks(Component, Blocks);

		Plan.Statistics.FinalExecutionCrossings += CountCrossings(Component);
	}
}

[[nodiscard]]
bool RectsOverlap(const FRect& A, const FRect& B)
{ return A.Left < B.Right && A.Right > B.Left && A.Top < B.Bottom && A.Bottom > B.Top; }

[[nodiscard]]
FRect MakeNodeObstacle(const FNodeState& Node, const double HorizontalClearance, const double VerticalClearance)
{
	return FRect{
		Node.Position.X - HorizontalClearance,
		Node.Position.Y - VerticalClearance,
		Node.Position.X + Node.Snapshot.Size.X + HorizontalClearance,
		Node.Position.Y + Node.Snapshot.Size.Y + VerticalClearance,
	};
}

double FLayoutBuilder::FindCollisionFreeY(
	const FNodeState& Node, const double X, const double DesiredY, const TArray<FRect>& Obstacles
) const
{ return FindCollisionFreeY(Node.Snapshot.Size, X, DesiredY, Obstacles); }

double FLayoutBuilder::FindCollisionFreeY(
	const FVector2D& Size, const double X, const double DesiredY, const TArray<FRect>& Obstacles
) const
{
	const double PlacementGrid = LayoutCell();
	TArray<double> Candidates{ IsGridEnabled() ? SnapNearest(DesiredY, PlacementGrid) : DesiredY };
	for (const FRect& Obstacle : Obstacles)
	{
		const bool bHorizontalOverlap = X < Obstacle.Right && X + Size.X > Obstacle.Left;
		if (bHorizontalOverlap)
		{
			Candidates.Add(IsGridEnabled() ? SnapUp(Obstacle.Bottom, PlacementGrid) : Obstacle.Bottom);
			Candidates.Add(IsGridEnabled() ? SnapDown(Obstacle.Top - Size.Y, PlacementGrid) : Obstacle.Top - Size.Y);
		}
	}
	Candidates.Sort(
		[DesiredY](const double A, const double B)
		{
			const double LeftDistance = FMath::Abs(A - DesiredY);
			const double RightDistance = FMath::Abs(B - DesiredY);
			return LeftDistance == RightDistance ? A < B : LeftDistance < RightDistance;
		}
	);

	for (const double Candidate : Candidates)
	{
		const FRect CandidateRect{ X, Candidate, X + Size.X, Candidate + Size.Y };
		bool bCollision = false;
		for (const FRect& Obstacle : Obstacles)
		{
			bCollision |= RectsOverlap(CandidateRect, Obstacle);
		}
		if (!bCollision) { return Candidate; }
	}
	return Candidates.IsEmpty() ? DesiredY : Candidates.Last();
}

double FLayoutBuilder::FindCollisionFreeProviderY(
	const FNodeState& Node, const double X, const double DesiredY, const EProviderSide ProviderSide, const TArray<FRect>& Obstacles
) const
{
	const double PlacementGrid = LayoutCell();
	const bool bAbove = ProviderSide == EProviderSide::Above;
	const double DirectionalStart =
		IsGridEnabled() ? (bAbove ? SnapDown(DesiredY, PlacementGrid) : SnapUp(DesiredY, PlacementGrid)) : DesiredY;
	TArray<double> Candidates{ DirectionalStart };
	for (const FRect& Obstacle : Obstacles)
	{
		const bool bHorizontalOverlap = X < Obstacle.Right && X + Node.Snapshot.Size.X > Obstacle.Left;
		if (!bHorizontalOverlap) { continue; }
		const double Candidate = bAbove ? Obstacle.Top - Node.Snapshot.Size.Y : Obstacle.Bottom;
		const double SnappedCandidate =
			IsGridEnabled() ? (bAbove ? SnapDown(Candidate, PlacementGrid) : SnapUp(Candidate, PlacementGrid)) : Candidate;
		if ((bAbove && SnappedCandidate <= DirectionalStart) || (!bAbove && SnappedCandidate >= DirectionalStart))
		{
			Candidates.Add(SnappedCandidate);
		}
	}
	Candidates.Sort([bAbove](const double A, const double B) { return bAbove ? A > B : A < B; });

	for (const double Candidate : Candidates)
	{
		const FRect CandidateRect{ X, Candidate, X + Node.Snapshot.Size.X, Candidate + Node.Snapshot.Size.Y };
		bool bCollision = false;
		for (const FRect& Obstacle : Obstacles)
		{
			bCollision |= RectsOverlap(CandidateRect, Obstacle);
		}
		if (!bCollision) { return Candidate; }
	}

	// A candidate immediately beyond the outermost horizontally relevant obstacle is always
	// directionally valid. This fallback also keeps malformed or zero-sized snapshots deterministic.
	double Extreme = DirectionalStart;
	for (const FRect& Obstacle : Obstacles)
	{
		if (X >= Obstacle.Right || X + Node.Snapshot.Size.X <= Obstacle.Left) { continue; }
		Extreme = bAbove ? FMath::Min(Extreme, Obstacle.Top - Node.Snapshot.Size.Y) : FMath::Max(Extreme, Obstacle.Bottom);
	}
	return IsGridEnabled() ? (bAbove ? SnapDown(Extreme, PlacementGrid) : SnapUp(Extreme, PlacementGrid)) : Extreme;
}

void FLayoutBuilder::PlacePureNode(
	const int32 NodeIndex,
	const TArray<int32>& PlacedTargets,
	const int32 PrimaryTarget,
	const EProviderSide ProviderSide,
	const double ProviderColumnWidth,
	TArray<FRect>& Obstacles
)
{
	FNodeState& Node = Nodes[NodeIndex];
	double DesiredX = 0.0;
	bool bHasX = false;
	TArray<double> DesiredPinYs;
	for (const int32 EdgeIndex : Node.DataOut)
	{
		const FDataEdgeState& Edge = DataEdges[EdgeIndex];
		if (!PlacedTargets.Contains(Edge.TargetNode)) { continue; }
		const FNodeState& Target = Nodes[Edge.TargetNode];
		const double CandidateX = Target.Position.X - Settings.PureNodeHorizontalSpacing - Node.Snapshot.Size.X;
		DesiredX = bHasX ? FMath::Min(DesiredX, CandidateX) : CandidateX;
		bHasX = true;
		const double TargetPinY = Target.Position.Y + GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.Offset.Y;
		DesiredPinYs.Add(TargetPinY - GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.Offset.Y);
	}
	if (PrimaryTarget != INDEX_NONE)
	{
		const double ProviderGap = FMath::Max(Settings.PureNodeHorizontalSpacing, LayoutCell());
		DesiredX = Nodes[PrimaryTarget].Position.X - ProviderGap - ProviderColumnWidth;
		bHasX = true;
	}
	const double ProviderGrid = LayoutCell();
	DesiredX = IsGridEnabled() ? SnapDown(DesiredX, ProviderGrid) : DesiredX;
	{
		double MinimumX = 0.0;
		bool bHasMinimumX = false;
		for (const int32 EdgeIndex : Node.DataIn)
		{
			const FNodeState& Source = Nodes[DataEdges[EdgeIndex].SourceNode];
			if (Source.bPlaced && IsExecutionParticipant(Source))
			{
				const double CandidateX = Source.Position.X + Source.Snapshot.Size.X + LayoutCell();
				MinimumX = bHasMinimumX ? FMath::Max(MinimumX, CandidateX) : CandidateX;
				bHasMinimumX = true;
			}
		}
		if (bHasMinimumX) { DesiredX = SnapUp(FMath::Max(DesiredX, MinimumX), LayoutCell()); }
	}
	double DesiredY = Median(MoveTemp(DesiredPinYs));
	if (PrimaryTarget != INDEX_NONE)
	{
		const FNodeState& Target = Nodes[PrimaryTarget];
		const double VerticalGap = FMath::Max(Settings.PureNodeVerticalSpacing, LayoutCell());
		DesiredY = ProviderSide == EProviderSide::Above ? Target.Position.Y - VerticalGap - Node.Snapshot.Size.Y
														: Target.Position.Y + Target.Snapshot.Size.Y + VerticalGap;
	}
	const double PositionY = FindCollisionFreeProviderY(Node, DesiredX, DesiredY, ProviderSide, Obstacles);
	Node.Position = FVector2D{ DesiredX, PositionY };
	Node.ProviderAnchor = PrimaryTarget;
	Node.bPlaced = true;
	const double VerticalClearance = FMath::Max(Settings.CollisionClearance, Settings.PureNodeVerticalSpacing);
	Obstacles.Add(MakeNodeObstacle(Node, Settings.CollisionClearance, VerticalClearance));
}

void FLayoutBuilder::PlacePureWave(FComponentState& Component, TArray<int32>& RemainingPureNodes)
{
	struct FCandidate
	{
		int32 Node{ INDEX_NONE };
		TArray<int32> Targets;
		int32 PrimaryTarget{ INDEX_NONE };
		int32 TargetPortOrder{ 0 };
		int64 ProviderColumnKey{ 0 };
		EProviderSide ProviderSide{ EProviderSide::Above };
	};
	TArray<FCandidate> Candidates;
	for (const int32 NodeIndex : RemainingPureNodes)
	{
		FCandidate Candidate;
		Candidate.Node = NodeIndex;
		Candidate.TargetPortOrder = MAX_int32;
		for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
		{
			const FDataEdgeState& Edge = DataEdges[EdgeIndex];
			if (Nodes[Edge.TargetNode].bPlaced && Nodes[Edge.TargetNode].Component == Nodes[NodeIndex].Component)
			{
				Candidate.Targets.AddUnique(Edge.TargetNode);
				const int32 PortOrder = GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.SemanticOrder;
				if (Candidate.PrimaryTarget == INDEX_NONE || PortOrder < Candidate.TargetPortOrder
					|| (PortOrder == Candidate.TargetPortOrder && ReadingNodeLess(Edge.TargetNode, Candidate.PrimaryTarget)))
				{
					Candidate.PrimaryTarget = Edge.TargetNode;
					Candidate.TargetPortOrder = PortOrder;
				}
			}
		}
		if (!Candidate.Targets.IsEmpty())
		{
			Candidate.Targets.Sort(
				[this](const int32 A, const int32 B)
				{
					return IsPreserveMode() ? AuthoredNodeLess(A, B)
											: StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value);
				}
			);
			const FNodeState& Provider = Nodes[Candidate.Node];
			const FNodeState& PrimaryTarget = Nodes[Candidate.PrimaryTarget];
			if (IsPreserveMode() && Provider.Snapshot.bHasOriginalPosition && PrimaryTarget.Snapshot.bHasOriginalPosition)
			{
				const double ProviderCenter = Provider.Snapshot.OriginalPosition.Y + Provider.Snapshot.Size.Y * 0.5;
				const double TargetCenter = PrimaryTarget.Snapshot.OriginalPosition.Y + PrimaryTarget.Snapshot.Size.Y * 0.5;
				Candidate.ProviderSide = ProviderCenter <= TargetCenter ? EProviderSide::Above : EProviderSide::Below;
			}
			else
			{
				Candidate.ProviderSide = Candidate.TargetPortOrder * 2 < PrimaryTarget.Ports.Num() ? EProviderSide::Above
																								   : EProviderSide::Below;
			}
			Candidate.ProviderColumnKey =
				FMath::RoundToInt64(Nodes[Candidate.PrimaryTarget].Position.X / FMath::Max(1.0, LayoutCell()));
			Candidates.Add(MoveTemp(Candidate));
		}
	}
	Candidates.Sort(
		[this](const FCandidate& A, const FCandidate& B)
		{
			const bool bLeftShared = A.Targets.Num() > 1;
			const bool bRightShared = B.Targets.Num() > 1;
			if (bLeftShared != bRightShared) { return !bLeftShared; }
			if (A.PrimaryTarget != B.PrimaryTarget)
			{
				const FVector2D& LeftPosition = Nodes[A.PrimaryTarget].Position;
				const FVector2D& RightPosition = Nodes[B.PrimaryTarget].Position;
				if (LeftPosition.Y != RightPosition.Y) { return LeftPosition.Y < RightPosition.Y; }
				if (LeftPosition.X != RightPosition.X) { return LeftPosition.X < RightPosition.X; }
				return IsPreserveMode()
						 ? AuthoredNodeLess(A.PrimaryTarget, B.PrimaryTarget)
						 : StableLess(Nodes[A.PrimaryTarget].Snapshot.Key.Value, Nodes[B.PrimaryTarget].Snapshot.Key.Value);
			}
			if (A.ProviderSide != B.ProviderSide) { return A.ProviderSide == EProviderSide::Above; }
			if (A.TargetPortOrder != B.TargetPortOrder)
			{
				return A.ProviderSide == EProviderSide::Above ? A.TargetPortOrder > B.TargetPortOrder
															  : A.TargetPortOrder < B.TargetPortOrder;
			}
			if (IsPreserveMode() && Nodes[A.Node].Snapshot.bHasOriginalPosition && Nodes[B.Node].Snapshot.bHasOriginalPosition
				&& Nodes[A.Node].Snapshot.OriginalPosition.Y != Nodes[B.Node].Snapshot.OriginalPosition.Y)
			{
				return Nodes[A.Node].Snapshot.OriginalPosition.Y < Nodes[B.Node].Snapshot.OriginalPosition.Y;
			}
			return StableLess(Nodes[A.Node].Snapshot.Key.Value, Nodes[B.Node].Snapshot.Key.Value);
		}
	);
	TMap<int64, double> ProviderColumnWidths;
	for (const FCandidate& Candidate : Candidates)
	{
		double& Width = ProviderColumnWidths.FindOrAdd(Candidate.ProviderColumnKey);
		Width = FMath::Max(Width, Nodes[Candidate.Node].Snapshot.Size.X);
	}

	TArray<FRect> Obstacles;
	const double VerticalClearance = FMath::Max(Settings.CollisionClearance, Settings.PureNodeVerticalSpacing);
	for (const int32 NodeIndex : Component.Nodes)
	{
		const FNodeState& Node = Nodes[NodeIndex];
		if (Node.bPlaced) { Obstacles.Add(MakeNodeObstacle(Node, Settings.CollisionClearance, VerticalClearance)); }
	}
	TSet<int32> PlacedThisWave;
	for (const FCandidate& Candidate : Candidates)
	{
		PlacePureNode(
			Candidate.Node,
			Candidate.Targets,
			Candidate.PrimaryTarget,
			Candidate.ProviderSide,
			ProviderColumnWidths.FindChecked(Candidate.ProviderColumnKey),
			Obstacles
		);
		PlacedThisWave.Add(Candidate.Node);
	}
	RemainingPureNodes.RemoveAll([&PlacedThisWave](const int32 NodeIndex) { return PlacedThisWave.Contains(NodeIndex); });
}

void FLayoutBuilder::PlaceDataOnlyAnchors(FComponentState& Component, TArray<int32>& RemainingPureNodes)
{
	TArray<int32> Sinks;
	for (const int32 NodeIndex : RemainingPureNodes)
	{
		bool bHasRemainingTarget = false;
		for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
		{
			bHasRemainingTarget |= RemainingPureNodes.Contains(DataEdges[EdgeIndex].TargetNode);
		}
		if (!bHasRemainingTarget) { Sinks.Add(NodeIndex); }
	}
	if (Sinks.IsEmpty() && !RemainingPureNodes.IsEmpty())
	{
		Sinks.Add(RemainingPureNodes[0]);
		AddDiagnostic(
			EDiagnosticSeverity::Warning,
			EDiagnosticCode::PureDataCycleFallback,
			Nodes[RemainingPureNodes[0]].Snapshot.Key.Value,
			TEXT("A pure-data cycle has no downstream anchor; its stable first node was used as the anchor.")
		);
	}
	if (IsPreserveMode())
	{
		Sinks.Sort([this](const int32 A, const int32 B) { return AuthoredNodeLess(A, B); });
	}
	const double VerticalClearance = FMath::Max(Settings.CollisionClearance, Settings.PureNodeVerticalSpacing);
	TArray<FRect> Obstacles;
	for (const int32 NodeIndex : Component.Nodes)
	{
		const FNodeState& Node = Nodes[NodeIndex];
		if (Node.bPlaced) { Obstacles.Add(MakeNodeObstacle(Node, Settings.CollisionClearance, VerticalClearance)); }
	}

	// The box the anchor and the input stack hanging from it cover, relative to the anchor's top-left.
	const auto Footprint = [this](const FNodeState& Node)
	{
		const FVector2D Size = Node.Snapshot.Size;
		if (!Settings.bStackFootprintAnchors || !UsesInputStacks() || Node.StackBlock.Y <= 0.0)
		{
			return FRect{ 0.0, 0.0, Size.X, Size.Y };
		}
		return FRect{
			-Node.StackLeft, -Node.StackAbove, FMath::Max(Size.X, Node.StackBlock.X), Node.StackBlock.Y - Node.StackAbove
		};
	};
	double DesiredY = 0.0;
	for (const int32 NodeIndex : Sinks)
	{
		FNodeState& Node = Nodes[NodeIndex];
		double PositionX = 0.0;
		if (IsPreserveMode() && Component.bHasAuthoredAnchor && Node.Snapshot.bHasOriginalPosition)
		{
			PositionX = SnapNearest(Node.Snapshot.OriginalPosition.X - Component.AuthoredAnchor.X, LayoutCell());
			DesiredY = SnapNearest(Node.Snapshot.OriginalPosition.Y - Component.AuthoredAnchor.Y, LayoutCell());
		}
		const FRect Box = Footprint(Node);
		const FVector2D BoxSize{ Box.Right - Box.Left, Box.Bottom - Box.Top };
		const double PositionY = FindCollisionFreeY(BoxSize, PositionX + Box.Left, DesiredY + Box.Top, Obstacles) - Box.Top;
		Node.Position = FVector2D{ PositionX, PositionY };
		Node.bPlaced = true;
		Obstacles.Add(
			FRect{
				PositionX + Box.Left - Settings.CollisionClearance,
				PositionY + Box.Top - VerticalClearance,
				PositionX + Box.Right + Settings.CollisionClearance,
				PositionY + Box.Bottom + VerticalClearance,
			}
		);
		DesiredY = PositionY + Box.Bottom + Settings.PureNodeVerticalSpacing;
	}
	TSet<int32> Anchors;
	for (const int32 NodeIndex : Sinks)
	{
		Anchors.Add(NodeIndex);
	}
	RemainingPureNodes.RemoveAll([&Anchors](const int32 NodeIndex) { return Anchors.Contains(NodeIndex); });
}

void FLayoutBuilder::PlaceStackedInputs()
{
	for (FComponentState& Component : Components)
	{
		TArray<int32> Unowned;
		bool bHasPlacedNode = false;
		for (const int32 NodeIndex : Component.Nodes)
		{
			const FNodeState& Node = Nodes[NodeIndex];
			bHasPlacedNode |= Node.bPlaced;
			if (Node.Snapshot.bIsPure && !IsExecutionParticipant(Node) && Node.StackOwner == INDEX_NONE)
			{
				Unowned.Add(NodeIndex);
			}
		}
		Unowned.Sort([this](const int32 A, const int32 B)
					 { return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value); });
		if (!bHasPlacedNode) { PlaceDataOnlyAnchors(Component, Unowned); }
		for (const int32 NodeIndex : Component.Nodes)
		{
			if (Nodes[NodeIndex].bPlaced && Nodes[NodeIndex].StackOwner == INDEX_NONE)
			{
				PlaceStackChildren(NodeIndex);
			}
		}
		// An input with no consumer in its subsection, or in a pure-data cycle, has no node to hang below.
		for (const int32 NodeIndex : Unowned)
		{
			if (Nodes[NodeIndex].bPlaced) { continue; }
			TArray<int32> Fallback{ NodeIndex };
			PlaceDataOnlyAnchors(Component, Fallback);
			PlaceStackChildren(NodeIndex);
			AddDiagnostic(
				EDiagnosticSeverity::Warning,
				EDiagnosticCode::PureDataCycleFallback,
				Nodes[NodeIndex].Snapshot.Key.Value,
				TEXT("A pure-data cycle could not reach a placed consumer; a stable fallback anchor was used.")
			);
		}
	}
}

void FLayoutBuilder::PlacePureDataNodes()
{
	if (UsesInputStacks())
	{
		PlaceStackedInputs();
		return;
	}
	for (FComponentState& Component : Components)
	{
		TArray<int32> RemainingPureNodes;
		bool bHasPlacedNode = false;
		for (const int32 NodeIndex : Component.Nodes)
		{
			bHasPlacedNode |= Nodes[NodeIndex].bPlaced;
			if (Nodes[NodeIndex].Snapshot.bIsPure && !IsExecutionParticipant(Nodes[NodeIndex]))
			{
				RemainingPureNodes.Add(NodeIndex);
			}
		}
		RemainingPureNodes.Sort(
			[this](const int32 A, const int32 B)
			{
				return IsPreserveMode() ? AuthoredNodeLess(A, B)
										: StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value);
			}
		);
		if (!bHasPlacedNode) { PlaceDataOnlyAnchors(Component, RemainingPureNodes); }
		while (!RemainingPureNodes.IsEmpty())
		{
			const int32 Before = RemainingPureNodes.Num();
			PlacePureWave(Component, RemainingPureNodes);
			if (RemainingPureNodes.Num() == Before)
			{
				const int32 FallbackNode = RemainingPureNodes[0];
				TArray<int32> Fallback{ FallbackNode };
				PlaceDataOnlyAnchors(Component, Fallback);
				RemainingPureNodes.RemoveAt(0, 1, EAllowShrinking::No);
				AddDiagnostic(
					EDiagnosticSeverity::Warning,
					EDiagnosticCode::PureDataCycleFallback,
					Nodes[FallbackNode].Snapshot.Key.Value,
					TEXT("A pure-data cycle could not reach a placed consumer; a stable fallback anchor was used.")
				);
			}
		}
	}
}

TArray<int32> FLayoutBuilder::ForwardExecutionChildren(const int32 NodeIndex) const
{
	TArray<int32> Children;
	for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
	{
		const int32 Target = ExecutionEdges[EdgeIndex].TargetNode;
		if (Nodes[Target].Component == Nodes[NodeIndex].Component && Nodes[Target].Rank > Nodes[NodeIndex].Rank)
		{
			Children.AddUnique(Target);
		}
	}
	return Children;
}

void FLayoutBuilder::BuildSliceKeys()
{
	if (!UsesBranchSlices()) { return; }
	// Every root and every output of a branching node opens a slice. Ranks only increase along
	// forward edges, so visiting by rank sees all of a node's offers before it passes its own key
	// on; a node reachable from several slices keeps the earliest one.
	for (const FComponentState& Component : Components)
	{
		TArray<int32> ExecutionNodes;
		for (const int32 NodeIndex : Component.Nodes)
		{
			if (IsExecutionParticipant(Nodes[NodeIndex])) { ExecutionNodes.Add(NodeIndex); }
		}
		ExecutionNodes.Sort(
			[this](const int32 A, const int32 B)
			{
				if (Nodes[A].Rank != Nodes[B].Rank) { return Nodes[A].Rank < Nodes[B].Rank; }
				return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value);
			}
		);
		TSet<int32> Assigned;
		const auto Offer = [this, &Assigned](const int32 NodeIndex, TArray<int32> Key)
		{
			FNodeState& Node = Nodes[NodeIndex];
			if (!Assigned.Contains(NodeIndex) || SliceKeyLess(Key, Node.SliceKey))
			{
				Node.SliceKey = MoveTemp(Key);
				Assigned.Add(NodeIndex);
			}
		};
		for (int32 RootIndex = 0; RootIndex < Component.Roots.Num(); ++RootIndex)
		{
			Offer(Component.Roots[RootIndex], TArray<int32>{ RootIndex });
		}
		for (const int32 NodeIndex : ExecutionNodes)
		{
			if (!Assigned.Contains(NodeIndex)) { Offer(NodeIndex, TArray<int32>{ 0 }); }
			const TArray<int32> Key = Nodes[NodeIndex].SliceKey;
			TArray<int32> Children = ForwardExecutionChildren(NodeIndex);
			// The spine child takes slot 0; the others keep pin order, those before the spine pin above it.
			int32 SpineChild = INDEX_NONE;
			for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
			{
				const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
				if (GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.bPreferredExecutionPort
					&& Children.Contains(Edge.TargetNode))
				{
					SpineChild = Edge.TargetNode;
					break;
				}
			}
			const int32 Above = Children.Num() > 1 ? Children.Find(SpineChild) : 0;
			if (Above > 0)
			{
				Children.RemoveAt(Above);
				Children.Insert(SpineChild, 0);
				AboveSliceCounts.Add(SliceKeyString(Key), Above);
			}
			for (int32 ChildIndex = 0; ChildIndex < Children.Num(); ++ChildIndex)
			{
				TArray<int32> ChildKey = Key;
				if (Children.Num() > 1) { ChildKey.Add(ChildIndex); }
				Offer(Children[ChildIndex], MoveTemp(ChildKey));
			}
		}
	}
}

int32 FLayoutBuilder::ResolveSliceOwner(const int32 NodeIndex) const
{
	int32 Current = NodeIndex;
	for (int32 Step = 0; Step < Nodes.Num() && Current != INDEX_NONE; ++Step)
	{
		if (IsExecutionParticipant(Nodes[Current])) { return Current; }
		Current = Nodes[Current].ProviderAnchor;
	}
	return INDEX_NONE;
}

void FLayoutBuilder::SeparateBranchSlices()
{
	if (!UsesBranchSlices()) { return; }
	const double Gap = LayoutCell() * static_cast<double>(Settings.BranchSliceGapCells);
	// Comment groups of every node. A comment box is its members' rectangle plus the padding.
	const bool bCommentAware = Settings.CommentPadding > 0.0 && !Snapshot.CommentGroups.IsEmpty();
	TArray<TArray<int32>> NodeGroups;
	if (bCommentAware)
	{
		NodeGroups.SetNum(Nodes.Num());
		for (int32 GroupIndex = 0; GroupIndex < Snapshot.CommentGroups.Num(); ++GroupIndex)
		{
			for (const FNodeKey& Key : Snapshot.CommentGroups[GroupIndex].Members)
			{
				if (const int32* NodeIndex = NodeByKey.Find(Key)) { NodeGroups[*NodeIndex].AddUnique(GroupIndex); }
			}
		}
	}
	struct FMember
	{
		int32 Node{ INDEX_NONE };
		int32 Vertex{ INDEX_NONE };
		TArray<int32> Key;
		/** Head of the join group this member belongs to, if any. */
		int32 Join{ INDEX_NONE };
		/** A wire point on the way out of its arm: it moves with the arm but does not size it. */
		bool bLeaving{ false };
	};
	for (const FComponentState& Component : Components)
	{
		if (Component.Roots.IsEmpty()) { continue; }
		const TMap<int32, int32> JoinHeads = Settings.bBranchSlicesClearOverlapOnly ? BuildSliceJoins(Component)
																					: TMap<int32, int32>{};

		const auto JoinOf = [&JoinHeads](const int32 NodeIndex)
		{
			const int32* Head = JoinHeads.Find(NodeIndex);
			return Head != nullptr ? *Head : INDEX_NONE;
		};
		TArray<FMember> Members;
		for (const int32 NodeIndex : Component.Nodes)
		{
			const FNodeState& Node = Nodes[NodeIndex];
			if (IsExecutionParticipant(Node))
			{
				Members.Add(FMember{ NodeIndex, INDEX_NONE, Node.SliceKey, JoinOf(NodeIndex) });
				continue;
			}
			if (!Node.bPlaced) { continue; }
			const int32 Owner = ResolveSliceOwner(NodeIndex);
			Members.Add(
				FMember{ NodeIndex,
						 INDEX_NONE,
						 Owner != INDEX_NONE ? Nodes[Owner].SliceKey : TArray<int32>{ 0 },
						 Owner != INDEX_NONE ? JoinOf(Owner) : INDEX_NONE }
			);
		}
		for (const FExecutionEdgeState& Edge : ExecutionEdges)
		{
			if (Nodes[Edge.SourceNode].Component != Nodes[Component.Nodes[0]].Component) { continue; }
			const TArray<int32>& SourceKey = Nodes[Edge.SourceNode].SliceKey;
			const TArray<int32>& TargetKey = Nodes[Edge.TargetNode].SliceKey;
			const bool bLeaving = !SliceKeyHasPrefix(TargetKey, SourceKey);
			const TArray<int32>& Key = bLeaving ? SourceKey : TargetKey;
			for (int32 ChainIndex = 1; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
			{
				Members.Add(FMember{ INDEX_NONE, Edge.Chain[ChainIndex], Key, JoinOf(Edge.TargetNode), bLeaving });
			}
		}

		// Every distinct parent prefix with two or more child slices is a branching level.
		// Deepest levels go first so outer levels move already-separated inner slices rigidly.
		TArray<TArray<int32>> Prefixes;
		for (const FMember& Member : Members)
		{
			for (int32 Length = 0; Length < Member.Key.Num(); ++Length)
			{
				TArray<int32> Prefix(Member.Key.GetData(), Length);
				if (!Prefixes.Contains(Prefix)) { Prefixes.Add(MoveTemp(Prefix)); }
			}
		}
		Prefixes.Sort([](const TArray<int32>& A, const TArray<int32>& B)
					  { return A.Num() != B.Num() ? A.Num() > B.Num() : SliceKeyLess(A, B); });

		const auto MemberRect = [this](const FMember& Member)
		{
			if (Member.Node != INDEX_NONE)
			{
				const FNodeState& Node = Nodes[Member.Node];
				return FRect{ Node.Position.X,
							  Node.Position.Y,
							  Node.Position.X + Node.Snapshot.Size.X,
							  Node.Position.Y + Node.Snapshot.Size.Y };
			}
			const FVector2D& Position = Vertices[Member.Vertex].Position;
			return FRect{ Position.X, Position.Y, Position.X, Position.Y };
		};
		const auto MoveMember = [this](const FMember& Member, const double Delta)
		{
			if (Member.Node == INDEX_NONE)
			{
				Vertices[Member.Vertex].Position.Y += Delta;
				return;
			}
			Nodes[Member.Node].Position.Y += Delta;
			if (Nodes[Member.Node].Vertex != INDEX_NONE) { Vertices[Nodes[Member.Node].Vertex].Position.Y += Delta; }
		};
		for (const TArray<int32>& Prefix : Prefixes)
		{
			const int32 Depth = Prefix.Num();
			TArray<int32> ChildIndices;
			for (const FMember& Member : Members)
			{
				if (Member.Key.Num() > Depth && SliceKeyHasPrefix(Member.Key, Prefix))
				{
					ChildIndices.AddUnique(Member.Key[Depth]);
				}
			}
			if (ChildIndices.Num() < 2) { continue; }
			ChildIndices.Sort();
			// Slot 0 is the spine. Slots 1..Above sit above it in pin order, the rest below it.
			const int32* AboveCount = AboveSliceCounts.Find(SliceKeyString(Prefix));
			const int32 Above = AboveCount != nullptr ? *AboveCount : 0;
			const auto IsAbove = [Above](const int32 Slot) { return Slot >= 1 && Slot <= Above; };
			TArray<int32> SlotOrder;
			for (int32 SlotIndex = 1; SlotIndex < ChildIndices.Num(); ++SlotIndex)
			{
				if (!IsAbove(ChildIndices[SlotIndex])) { SlotOrder.Add(ChildIndices[SlotIndex]); }
			}
			for (int32 SlotIndex = ChildIndices.Num() - 1; SlotIndex >= 1; --SlotIndex)
			{
				if (IsAbove(ChildIndices[SlotIndex])) { SlotOrder.Add(ChildIndices[SlotIndex]); }
			}
			for (const int32 Child : SlotOrder)
			{
				const bool bUp = IsAbove(Child);
				bool bHasPrevious = false;
				double PreviousEdge = 0.0;
				bool bHasSlice = false;
				double SliceTop = 0.0;
				double SliceBottom = 0.0;
				double SliceLeft = 0.0;
				double SliceRight = 0.0;
				// Join groups move with the slice but do not widen it: they are cleared separately below.
				bool bHasOwnWidth = false;
				double OwnLeft = 0.0;
				double OwnRight = 0.0;
				TArray<int32> SliceGroups;
				for (const FMember& Member : Members)
				{
					if (!SliceKeyHasPrefix(Member.Key, Prefix)) { continue; }
					const int32 Slot = Member.Key.Num() == Depth ? 0 : Member.Key[Depth];
					if (Slot != Child || Member.Key.Num() <= Depth) { continue; }
					if (Member.bLeaving)
					{
						// A slice moved toward the spine carries its outgoing wires along: they widen it.
						if (Settings.bBranchSlicesMoveTowardSpine && Member.Join == INDEX_NONE)
						{
							const FRect Rect = MemberRect(Member);
							OwnLeft = bHasOwnWidth ? FMath::Min(OwnLeft, Rect.Left) : Rect.Left;
							OwnRight = bHasOwnWidth ? FMath::Max(OwnRight, Rect.Right) : Rect.Right;
							bHasOwnWidth = true;
						}
						continue;
					}
					if (bCommentAware && Member.Node != INDEX_NONE)
					{
						for (const int32 Group : NodeGroups[Member.Node])
						{
							SliceGroups.AddUnique(Group);
						}
					}
					const FRect Rect = MemberRect(Member);
					SliceTop = bHasSlice ? FMath::Min(SliceTop, Rect.Top) : Rect.Top;
					SliceBottom = bHasSlice ? FMath::Max(SliceBottom, Rect.Bottom) : Rect.Bottom;
					SliceLeft = bHasSlice ? FMath::Min(SliceLeft, Rect.Left) : Rect.Left;
					SliceRight = bHasSlice ? FMath::Max(SliceRight, Rect.Right) : Rect.Right;
					bHasSlice = true;
					if (Member.Join != INDEX_NONE) { continue; }
					OwnLeft = bHasOwnWidth ? FMath::Min(OwnLeft, Rect.Left) : Rect.Left;
					OwnRight = bHasOwnWidth ? FMath::Max(OwnRight, Rect.Right) : Rect.Right;
					bHasOwnWidth = true;
				}
				if (bHasOwnWidth)
				{
					SliceLeft = OwnLeft;
					SliceRight = OwnRight;
				}
				TArray<const FMember*> Placed;
				for (const FMember& Member : Members)
				{
					if (!SliceKeyHasPrefix(Member.Key, Prefix)) { continue; }
					const int32 Slot = Member.Key.Num() == Depth ? 0 : Member.Key[Depth];
					if ((Slot == Child && Member.Key.Num() > Depth) || Member.bLeaving) { continue; }
					// Placed already: the spine and the slots between it and this one on the same side.
					const bool bPlaced = Slot == 0
									  || (bUp ? IsAbove(Slot) && Slot > Child : !IsAbove(Slot) && Slot < Child);
					if (bPlaced) { Placed.Add(&Member); }
				}
				// Boxes of comments the slice is not in, drawn around their placed members.
				TMap<int32, FRect> ForeignFrames;
				if (bCommentAware)
				{
					for (const FMember* Member : Placed)
					{
						if (Member->Node == INDEX_NONE) { continue; }
						const FRect Rect = MemberRect(*Member);
						for (const int32 Group : NodeGroups[Member->Node])
						{
							if (SliceGroups.Contains(Group)) { continue; }
							if (FRect* Frame = ForeignFrames.Find(Group))
							{
								*Frame = FRect{ FMath::Min(Frame->Left, Rect.Left),
												FMath::Min(Frame->Top, Rect.Top),
												FMath::Max(Frame->Right, Rect.Right),
												FMath::Max(Frame->Bottom, Rect.Bottom) };
							}
							else
							{
								ForeignFrames.Add(Group, Rect);
							}
						}
					}
					const double Padding = Settings.CommentPadding;
					for (TPair<int32, FRect>& Frame : ForeignFrames)
					{
						Frame.Value = FRect{ Frame.Value.Left - Padding,
											 Frame.Value.Top - Padding,
											 Frame.Value.Right + Padding,
											 Frame.Value.Bottom + Padding };
					}
				}
				for (const FMember* Member : Placed)
				{
					FRect Rect = MemberRect(*Member);
					// The slice's own comment box reaches this far past its members.
					double Reach = 0.0;
					if (bCommentAware && Member->Node != INDEX_NONE)
					{
						const TArray<int32>& Groups = NodeGroups[Member->Node];
						for (const int32 Group : Groups)
						{
							if (const FRect* Frame = ForeignFrames.Find(Group))
							{
								Rect = FRect{ FMath::Min(Rect.Left, Frame->Left),
											  FMath::Min(Rect.Top, Frame->Top),
											  FMath::Max(Rect.Right, Frame->Right),
											  FMath::Max(Rect.Bottom, Frame->Bottom) };
							}
						}
						const bool bOutsideSliceComment =
							SliceGroups.ContainsByPredicate([&Groups](const int32 Group)
															{ return !Groups.Contains(Group); });
						if (bOutsideSliceComment) { Reach = Settings.CommentPadding; }
					}
					if (Settings.bBranchSlicesClearOverlapOnly && bHasSlice
						&& (Rect.Right + LayoutCell() <= SliceLeft - Reach || SliceRight + Reach + LayoutCell() <= Rect.Left))
					{
						continue;
					}
					const double Edge = bUp ? Rect.Top - Reach : Rect.Bottom + Reach;
					PreviousEdge = !bHasPrevious ? Edge
								 : bUp           ? FMath::Min(PreviousEdge, Edge)
												 : FMath::Max(PreviousEdge, Edge);
					bHasPrevious = true;
				}
				if (!bHasPrevious || !bHasSlice) { continue; }
				double Delta = 0.0;
				if (bUp)
				{
					const double Height = SliceBottom - SliceTop;
					const double Nearest = FMath::FloorToDouble((PreviousEdge - Gap - Height) / LayoutCell())
										 * LayoutCell();
					const double TargetTop =
						Settings.bBranchSlicesMoveTowardSpine
							? Nearest
							: FMath::Min(Nearest, FMath::FloorToDouble(SliceTop / LayoutCell()) * LayoutCell());
					Delta = TargetTop - SliceTop;

					if (Settings.bBranchSlicesMoveTowardSpine ? FMath::IsNearlyZero(Delta) : Delta >= 0.0) { continue; }
				}
				else
				{
					const double Nearest = SnapUp(PreviousEdge + Gap, LayoutCell());
					const double TargetTop = Settings.bBranchSlicesMoveTowardSpine
											   ? Nearest
											   : FMath::Max(Nearest, SnapUp(SliceTop, LayoutCell()));
					Delta = TargetTop - SliceTop;
					if (Settings.bBranchSlicesMoveTowardSpine ? FMath::IsNearlyZero(Delta) : Delta <= 0.0) { continue; }
				}

				for (const FMember& Member : Members)
				{
					if (Member.Key.Num() <= Depth || Member.Key[Depth] != Child || !SliceKeyHasPrefix(Member.Key, Prefix))
					{
						continue;
					}
					MoveMember(Member, Delta);
				}
			}
		}
		if (JoinHeads.IsEmpty()) { continue; }

		// Each join group steps away from the spine, one cell at a time, until every node in it is a
		// cell clear of every other node on some axis. A group that cannot clear stays where it was.
		TArray<int32> Groups;
		for (const TPair<int32, int32>& Pair : JoinHeads)
		{
			Groups.AddUnique(Pair.Value);
		}
		Groups.Sort(
			[this](const int32 A, const int32 B)
			{
				if (Nodes[A].Rank != Nodes[B].Rank) { return Nodes[A].Rank < Nodes[B].Rank; }
				return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value);
			}
		);
		constexpr int32 MaxJoinSteps = 32;
		for (const int32 Head : Groups)
		{
			const auto Collides = [&]()
			{
				for (const FMember& Member : Members)
				{
					if (Member.Node == INDEX_NONE || Member.Join != Head) { continue; }
					const FRect Rect = MemberRect(Member);
					for (const FMember& Other : Members)
					{
						if (Other.Node == INDEX_NONE || Other.Join == Head) { continue; }
						const FRect OtherRect = MemberRect(Other);
						const bool bApartX = Rect.Right + LayoutCell() <= OtherRect.Left
										  || OtherRect.Right + LayoutCell() <= Rect.Left;
						const bool bApartY = Rect.Bottom + LayoutCell() <= OtherRect.Top
										  || OtherRect.Bottom + LayoutCell() <= Rect.Top;
						if (!bApartX && !bApartY) { return true; }
					}
				}
				return false;
			};
			if (!Collides()) { continue; }
			const double Step = IsSliceAbove(Nodes[Head].SliceKey) ? -LayoutCell() : LayoutCell();
			int32 Steps = 0;
			do
			{
				for (const FMember& Member : Members)
				{
					if (Member.Join == Head) { MoveMember(Member, Step); }
				}
				++Steps;
			}
			while (Steps < MaxJoinSteps && Collides());
			if (Collides())
			{
				for (const FMember& Member : Members)
				{
					if (Member.Join == Head) { MoveMember(Member, -Step * static_cast<double>(Steps)); }
				}
			}
		}
	}
}

TMap<int32, int32> FLayoutBuilder::BuildSliceJoins(const FComponentState& Component) const
{
	// A join sits in an arm but is also reached from outside that arm and its ancestors. It heads a
	// group of the nodes that follow it inside its own slice.
	TArray<int32> Heads;
	for (const int32 NodeIndex : Component.Nodes)
	{
		const FNodeState& Node = Nodes[NodeIndex];
		if (!IsExecutionParticipant(Node)) { continue; }
		bool bJoin = false;
		for (const int32 EdgeIndex : Node.ExecutionIn)
		{
			const FNodeState& Source = Nodes[ExecutionEdges[EdgeIndex].SourceNode];
			if (Source.Component != Node.Component || Source.Rank >= Node.Rank) { continue; }
			bJoin = EntersArmFromOutside(Node.SliceKey, Source.SliceKey);
			if (bJoin) { break; }
		}
		if (bJoin) { Heads.Add(NodeIndex); }
	}
	TMap<int32, int32> JoinHeads;
	for (const int32 Head : Heads)
	{
		JoinHeads.Add(Head, Head);
	}
	for (const int32 Head : Heads)
	{
		TArray<int32> Open{ Head };
		while (!Open.IsEmpty())
		{
			const int32 Current = Open.Pop();
			for (const int32 Child : ForwardExecutionChildren(Current))
			{
				if (JoinHeads.Contains(Child) || !SliceKeyHasPrefix(Nodes[Child].SliceKey, Nodes[Head].SliceKey))
				{
					continue;
				}
				JoinHeads.Add(Child, Head);
				Open.Add(Child);
			}
		}
	}
	return JoinHeads;
}

int32 FLayoutBuilder::OuterSliceSide(const TArray<int32>& Key, const int32 FromDepth) const
{
	// The outermost arm at or below FromDepth decides: +1 above its spine, -1 below, 0 on the spine.
	for (int32 Depth = FMath::Max(1, FromDepth); Depth < Key.Num(); ++Depth)
	{
		if (Key[Depth] == 0) { continue; }
		const int32* AboveCount = AboveSliceCounts.Find(SliceKeyString(TArray<int32>(Key.GetData(), Depth)));
		return AboveCount != nullptr && Key[Depth] <= *AboveCount ? 1 : -1;
	}
	return 0;
}

void FLayoutBuilder::BuildJoinLaneConstraints()
{
	if (!UsesBranchSlices() || !Settings.bJoinLanesTowardSpine) { return; }
	// A join's lane is the join and the wire points that reach it from outside its arm. In each
	// column it runs on the spine side of every arm node on the same side under the branching level
	// the join spans, so the arms can share one row and the lane passes between them and the spine.
	struct FLanePoint
	{
		int32 Vertex{ INDEX_NONE };
		TArray<int32> Scope;
		int32 Side{ 0 };
	};
	for (const FComponentState& Component : Components)
	{
		if (Component.Roots.IsEmpty()) { continue; }
		const TMap<int32, int32> Joins = BuildSliceJoins(Component);
		TArray<int32> Heads;
		for (const TPair<int32, int32>& Pair : Joins)
		{
			if (Pair.Key == Pair.Value) { Heads.Add(Pair.Key); }
		}
		Heads.Sort([this](const int32 A, const int32 B)
				   { return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value); });
		TArray<FLanePoint> Points;
		TSet<int32> PointVertices;
		for (const int32 Head : Heads)
		{
			const FNodeState& Join = Nodes[Head];
			const TArray<int32>& JoinKey = Join.SliceKey;
			int32 JoinScope = JoinKey.Num();
			TArray<TPair<int32, int32>> WirePoints;
			for (const int32 EdgeIndex : Join.ExecutionIn)
			{
				const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
				const FNodeState& Source = Nodes[Edge.SourceNode];
				if (Source.Component != Join.Component || Source.Rank >= Join.Rank) { continue; }
				if (!EntersArmFromOutside(JoinKey, Source.SliceKey)) { continue; }
				int32 Shared = 0;
				while (Shared < JoinKey.Num() && Shared < Source.SliceKey.Num()
					   && JoinKey[Shared] == Source.SliceKey[Shared])
				{
					++Shared;
				}
				JoinScope = FMath::Min(JoinScope, Shared);
				for (int32 ChainIndex = 1; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
				{
					WirePoints.Add(TPair<int32, int32>(Edge.Chain[ChainIndex], Shared));
				}
			}
			const int32 Side = OuterSliceSide(JoinKey, JoinScope);
			if (Side == 0) { continue; }
			JoinLaneHeads.Add(Head);
			Points.Add(FLanePoint{ Join.Vertex, TArray<int32>(JoinKey.GetData(), JoinScope), Side });
			PointVertices.Add(Join.Vertex);
			for (const TPair<int32, int32>& Wire : WirePoints)
			{
				Points.Add(FLanePoint{ Wire.Key, TArray<int32>(JoinKey.GetData(), Wire.Value), Side });
				PointVertices.Add(Wire.Key);
			}
		}

		TMap<int32, TArray<FOrderConstraint>> ByRank;
		for (const FLanePoint& Point : Points)
		{
			const int32 Rank = Vertices[Point.Vertex].Rank;
			for (const int32 Other : Component.Layers[Rank])
			{
				if (PointVertices.Contains(Other) || Vertices[Other].bVirtual) { continue; }
				const TArray<int32>& OtherKey = Nodes[Vertices[Other].Node].SliceKey;
				if (!SliceKeyHasPrefix(OtherKey, Point.Scope)) { continue; }
				const int32 OtherSide = OuterSliceSide(OtherKey, Point.Scope.Num());
				if (OtherSide == -Point.Side) { continue; }
				// Same-side arm nodes stay outside the lane; spine nodes stay on its far side.
				const bool bOtherFirst = (OtherSide == Point.Side) == (Point.Side > 0);
				const FString& Subject = Vertices[Point.Vertex].StableKey;
				ByRank.FindOrAdd(Rank).Add(
					bOtherFirst ? FOrderConstraint{ Other, Point.Vertex, Subject }
								: FOrderConstraint{ Point.Vertex, Other, Subject }
				);
			}
		}
		// A column whose lane order would contradict its branch order keeps the branch order only.
		for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
		{
			const TArray<FOrderConstraint>* Lane = ByRank.Find(Rank);
			if (Lane == nullptr) { continue; }
			const TArray<int32>& Layer = Component.Layers[Rank];
			TMap<int32, int32> InDegree;
			TMap<int32, TArray<int32>> Out;
			for (const int32 VertexIndex : Layer)
			{
				InDegree.Add(VertexIndex, 0);
			}
			const TArray<FOrderConstraint>* Branch = &BranchConstraints;
			for (const TArray<FOrderConstraint>* Set : { Branch, Lane })
			{
				for (const FOrderConstraint& Constraint : *Set)
				{
					if (!InDegree.Contains(Constraint.Before) || !InDegree.Contains(Constraint.After)) { continue; }
					Out.FindOrAdd(Constraint.Before).Add(Constraint.After);
					++InDegree.FindChecked(Constraint.After);
				}
			}
			TArray<int32> Ready;
			for (const int32 VertexIndex : Layer)
			{
				if (InDegree.FindChecked(VertexIndex) == 0) { Ready.Add(VertexIndex); }
			}
			int32 Visited = 0;
			while (!Ready.IsEmpty())
			{
				const int32 VertexIndex = Ready.Pop();
				++Visited;
				if (const TArray<int32>* Targets = Out.Find(VertexIndex))
				{
					for (const int32 Target : *Targets)
					{
						if (--InDegree.FindChecked(Target) == 0) { Ready.Add(Target); }
					}
				}
			}
			if (Visited == Layer.Num()) { JoinLaneConstraints.Append(*Lane); }
		}
	}
}

bool FLayoutBuilder::IsSliceAbove(const TArray<int32>& Key) const
{
	// The deepest branching level decides: slots 1..Above sit above that level's spine.
	for (int32 Depth = Key.Num() - 1; Depth >= 1; --Depth)
	{
		if (Key[Depth] == 0) { continue; }
		const int32* AboveCount = AboveSliceCounts.Find(SliceKeyString(TArray<int32>(Key.GetData(), Depth)));
		return AboveCount != nullptr && Key[Depth] <= *AboveCount;
	}
	return false;
}

void FLayoutBuilder::PlaceDataNodesAndSlices()
{
	PlacePureDataNodes();
	if (!UsesBranchSlices()) { return; }
	// Slices move providers with their consumers, but a stack displaced by a neighbouring lane
	// keeps that displacement. Re-place every provider against the separated slices, then
	// separate once more for any stack that grew.
	SeparateBranchSlices();
	for (FNodeState& Node : Nodes)
	{
		if (Node.Snapshot.bIsPure && !IsExecutionParticipant(Node))
		{
			Node.bPlaced = false;
			Node.ProviderAnchor = INDEX_NONE;
		}
	}
	const int32 FirstRepeatedDiagnostic = Plan.Diagnostics.Num();
	PlacePureDataNodes();
	for (int32 Index = Plan.Diagnostics.Num() - 1; Index >= FirstRepeatedDiagnostic; --Index)
	{
		bool bDuplicate = false;
		for (int32 Earlier = 0; Earlier < FirstRepeatedDiagnostic && !bDuplicate; ++Earlier)
		{
			bDuplicate = Plan.Diagnostics[Earlier].Code == Plan.Diagnostics[Index].Code
					  && StableEqual(Plan.Diagnostics[Earlier].SubjectKey, Plan.Diagnostics[Index].SubjectKey);
		}
		if (bDuplicate) { Plan.Diagnostics.RemoveAt(Index, 1, EAllowShrinking::No); }
	}
	SeparateBranchSlices();
}

FRect FLayoutBuilder::CalculateComponentBounds(const FComponentState& Component) const
{
	FRect Bounds;
	bool bInitialized = false;
	const auto Expand = [&Bounds, &bInitialized](const FRect& Rect)
	{
		if (!bInitialized)
		{
			Bounds = Rect;
			bInitialized = true;
			return;
		}
		Bounds.Left = FMath::Min(Bounds.Left, Rect.Left);
		Bounds.Top = FMath::Min(Bounds.Top, Rect.Top);
		Bounds.Right = FMath::Max(Bounds.Right, Rect.Right);
		Bounds.Bottom = FMath::Max(Bounds.Bottom, Rect.Bottom);
	};
	for (const int32 NodeIndex : Component.Nodes)
	{
		const FNodeState& Node = Nodes[NodeIndex];
		Expand(
			FRect{ Node.Position.X,
				   Node.Position.Y,
				   Node.Position.X + Node.Snapshot.Size.X,
				   Node.Position.Y + Node.Snapshot.Size.Y }
		);
	}
	for (const int32 VertexIndex : Component.Vertices)
	{
		const FVertexState& Vertex = Vertices[VertexIndex];
		if (Vertex.bVirtual)
		{
			Expand(
				FRect{ Vertex.Position.X - Settings.CollisionClearance,
					   Vertex.Position.Y - Settings.CollisionClearance,
					   Vertex.Position.X + Settings.CollisionClearance,
					   Vertex.Position.Y + Settings.CollisionClearance }
			);
		}
	}
	return Bounds;
}

void FLayoutBuilder::OffsetComponent(FComponentState& Component, const FVector2D& Offset)
{
	Component.PackedOffset = Offset;
	for (const int32 NodeIndex : Component.Nodes)
	{
		Nodes[NodeIndex].Position += Offset;
	}
	for (const int32 VertexIndex : Component.Vertices)
	{
		Vertices[VertexIndex].Position += Offset;
	}
}

void FLayoutBuilder::TuckCommentDataIslands()
{
	// A data-only island whose nodes all belong to one comment is drawn beside that comment's members
	// in its leading subsection, where the comment can enclose it without enclosing anything else.
	// Without such a place it keeps its own slice and the adapter reports any capture.
	if (IsPreserveMode() || Snapshot.CommentGroups.IsEmpty()) { return; }
	const double Cell = LayoutCell();
	const auto NodeRect = [this](const int32 NodeIndex)
	{
		const FNodeState& Node = Nodes[NodeIndex];
		return FRect{ Node.Position.X,
					  Node.Position.Y,
					  Node.Position.X + Node.Snapshot.Size.X,
					  Node.Position.Y + Node.Snapshot.Size.Y };
	};
	const auto Unite = [](const FRect& A, const FRect& B)
	{
		return FRect{ FMath::Min(A.Left, B.Left),
					  FMath::Min(A.Top, B.Top),
					  FMath::Max(A.Right, B.Right),
					  FMath::Max(A.Bottom, B.Bottom) };
	};
	const auto Inflate = [](const FRect& Rect, const double Amount)
	{ return FRect{ Rect.Left - Amount, Rect.Top - Amount, Rect.Right + Amount, Rect.Bottom + Amount }; };

	for (const FCommentGroupSnapshot& Group : Snapshot.CommentGroups)
	{
		TSet<int32> Members;
		for (const FNodeKey& Key : Group.Members)
		{
			if (const int32* NodeIndex = NodeByKey.Find(Key)) { Members.Add(*NodeIndex); }
		}
		int32 Leader = INDEX_NONE;
		TArray<int32> Islands;
		for (const int32 NodeIndex : Members)
		{
			const int32 ComponentIndex = Nodes[NodeIndex].Component;
			if (!Components.IsValidIndex(ComponentIndex)) { continue; }
			if (IsExecutionParticipant(Nodes[NodeIndex]))
			{
				Leader = Leader == INDEX_NONE ? ComponentIndex : FMath::Min(Leader, ComponentIndex);
			}
			else
			{
				Islands.AddUnique(ComponentIndex);
			}
		}
		if (Leader == INDEX_NONE) { continue; }
		Islands.Sort();
		for (const int32 IslandIndex : Islands)
		{
			if (IslandIndex == Leader) { continue; }
			FComponentState& Island = Components[IslandIndex];
			const bool bOnlyCommentData =
				!Island.Nodes.IsEmpty() && Island.Vertices.IsEmpty()
				&& !Island.Nodes.ContainsByPredicate(
					[this, &Members](const int32 NodeIndex)
					{ return !Members.Contains(NodeIndex) || IsExecutionParticipant(Nodes[NodeIndex]); }
				);
			const bool bLinkedOutside = DataEdges.ContainsByPredicate(
				[this, IslandIndex](const FDataEdgeState& Edge)
				{
					return (Nodes[Edge.SourceNode].Component == IslandIndex)
						!= (Nodes[Edge.TargetNode].Component == IslandIndex);
				}
			);
			if (!bOnlyCommentData || bLinkedOutside) { continue; }

			FComponentState& Host = Components[Leader];
			TOptional<FRect> MemberBounds;
			for (const int32 NodeIndex : Host.Nodes)
			{
				if (!Members.Contains(NodeIndex)) { continue; }
				MemberBounds = MemberBounds.IsSet() ? Unite(*MemberBounds, NodeRect(NodeIndex)) : NodeRect(NodeIndex);
			}
			if (!MemberBounds.IsSet()) { continue; }
			const FRect IslandBounds = CalculateComponentBounds(Island);
			const double Height = IslandBounds.Bottom - IslandBounds.Top;
			const FVector2D Candidates[] = {
				{ SnapUp(MemberBounds->Left,         Cell), SnapUp(MemberBounds->Bottom + Cell,         Cell) },
				{ SnapUp(MemberBounds->Right + Cell, Cell), SnapUp(MemberBounds->Top,                   Cell) },
				{ SnapUp(MemberBounds->Left,         Cell), SnapDown(MemberBounds->Top - Cell - Height, Cell) },
			};
			for (const FVector2D& Candidate : Candidates)
			{
				const FVector2D Delta = Candidate - FVector2D{ IslandBounds.Left, IslandBounds.Top };
				const FRect Placed{ IslandBounds.Left + Delta.X,
									IslandBounds.Top + Delta.Y,
									IslandBounds.Right + Delta.X,
									IslandBounds.Bottom + Delta.Y };
				const FRect Enclosure = Inflate(Unite(*MemberBounds, Placed), Cell);
				const FRect Clearance = Inflate(Placed, Cell);
				const bool bBlocked = Host.Nodes.ContainsByPredicate(
					[&](const int32 NodeIndex)
					{ return RectsOverlap(NodeRect(NodeIndex), Members.Contains(NodeIndex) ? Clearance : Enclosure); }
				);
				if (bBlocked) { continue; }
				for (const int32 NodeIndex : Island.Nodes)
				{
					Nodes[NodeIndex].Position += Delta;
					Nodes[NodeIndex].Component = Leader;
				}
				Host.Nodes.Append(Island.Nodes);
				Island.Nodes.Reset();
				MemberBounds = Unite(*MemberBounds, Placed);
				break;
			}
		}
	}
}

void FLayoutBuilder::PackComponents()
{
	if (IsPreserveMode())
	{
		const double BandGap = SnapUp(FMath::Max(Settings.ComponentSpacing.Y, LayoutCell()), LayoutCell());
		double PreviousBandBottom = 0.0;
		bool bHasPreviousBand = false;
		for (FComponentState& Component : Components)
		{
			const FRect Bounds = CalculateComponentBounds(Component);
			FVector2D Offset{ FVector2D::ZeroVector };
			if (Component.bHasAuthoredAnchor && Component.AnchorNode != INDEX_NONE)
			{
				const FVector2D PlannedAnchor = Nodes[Component.AnchorNode].Position;
				const FVector2D SnappedAnchor{
					SnapNearest(Component.AuthoredAnchor.X, LayoutCell()),
					SnapNearest(Component.AuthoredAnchor.Y, LayoutCell()),
				};
				Offset = SnappedAnchor - PlannedAnchor;
			}
			else
			{
				Offset.X = SnapNearest(Bounds.Left, LayoutCell()) - Bounds.Left;
				Offset.Y = bHasPreviousBand ? PreviousBandBottom + BandGap - Bounds.Top : -Bounds.Top;
			}
			const double ShiftedTop = Bounds.Top + Offset.Y;
			if (bHasPreviousBand && ShiftedTop < PreviousBandBottom + BandGap)
			{
				Offset.Y += SnapUp(PreviousBandBottom + BandGap - ShiftedTop, LayoutCell());
			}
			OffsetComponent(Component, Offset);
			PreviousBandBottom = Bounds.Bottom + Offset.Y;
			bHasPreviousBand = true;
		}
		return;
	}

	// Canonical reflow uses one document-wide root column and only advances downward.
	// The first subsection root is local (0, 0); every later root is snapped to the
	// subsection-gutter cadence after the complete previous bounds.
	const double BandGap = SnapUp(FMath::Max(Settings.ComponentSpacing.Y, LayoutCell()), LayoutCell());
	double PreviousBandBottom = 0.0;
	bool bHasPreviousBand = false;
	if (Settings.bAlignSubsectionBoundsToCell)
	{
		// Each complete subsection, providers included, starts on the document's left edge and on
		// a whole cell at least one gutter below the previous slice; the first starts at (0, 0).
		const auto IsUnwired = [this](const FComponentState& Component)
		{
			for (const int32 NodeIndex : Component.Nodes)
			{
				const FNodeState& Node = Nodes[NodeIndex];
				if (!Node.ExecutionIn.IsEmpty() || !Node.ExecutionOut.IsEmpty() || !Node.DataIn.IsEmpty()
					|| !Node.DataOut.IsEmpty())
				{
					return false;
				}
			}
			return !Component.Nodes.IsEmpty();
		};
		const bool bShareRow = UsesDocumentRule(Settings.bUnwiredNodesShareRow);
		const double RowGap = SnapUp(LayoutCell() + 2.0 * Settings.CommentPadding, LayoutCell());
		double DocumentRight = 0.0;
		double RowTop = 0.0;
		double RowRight = 0.0;
		bool bRowOpen = false;
		for (FComponentState& Component : Components)
		{
			if (Component.Nodes.IsEmpty() && Component.Vertices.IsEmpty()) { continue; }
			const FRect Bounds = CalculateComponentBounds(Component);
			const bool bUnwired = bShareRow && IsUnwired(Component);
			const double Width = Bounds.Right - Bounds.Left;
			if (bUnwired && bRowOpen && RowRight + RowGap + Width <= FMath::Max(DocumentRight, 8.0 * LayoutCell()))
			{
				const double Left = SnapUp(RowRight + RowGap, LayoutCell());
				const FVector2D Offset{ Left - Bounds.Left, RowTop - Bounds.Top };
				OffsetComponent(Component, Offset);
				RowRight = Bounds.Right + Offset.X;
				PreviousBandBottom = FMath::Max(PreviousBandBottom, Bounds.Bottom + Offset.Y);
				continue;
			}
			const double Top = bHasPreviousBand ? SnapUp(PreviousBandBottom + BandGap, LayoutCell()) : 0.0;
			const FVector2D Offset{ -Bounds.Left, Top - Bounds.Top };
			OffsetComponent(Component, Offset);
			PreviousBandBottom = Bounds.Bottom + Offset.Y;
			DocumentRight = FMath::Max(DocumentRight, Bounds.Right + Offset.X);
			bHasPreviousBand = true;
			bRowOpen = bUnwired;
			RowTop = Top;
			RowRight = Bounds.Right + Offset.X;
		}
		return;
	}
	for (FComponentState& Component : Components)
	{
		if (Component.Nodes.IsEmpty() && Component.Vertices.IsEmpty()) { continue; }
		const FRect Bounds = CalculateComponentBounds(Component);
		const FVector2D AnchorPosition = Component.AnchorNode != INDEX_NONE ? Nodes[Component.AnchorNode].Position
																			: FVector2D{ Bounds.Left, Bounds.Top };
		const double BoundsTopFromAnchor = Bounds.Top - AnchorPosition.Y;
		const double RequiredAnchorY = bHasPreviousBand ? PreviousBandBottom + BandGap - BoundsTopFromAnchor : 0.0;
		const double AnchorY = bHasPreviousBand ? SnapUp(RequiredAnchorY, BandGap) : 0.0;
		const FVector2D Offset{ -AnchorPosition.X, AnchorY - AnchorPosition.Y };
		OffsetComponent(Component, Offset);
		PreviousBandBottom = Bounds.Bottom + Offset.Y;
		bHasPreviousBand = true;
	}
}

void FLayoutBuilder::ShiftSubsectionsForDataFlow()
{
	if (!UsesDocumentRule(Settings.bShiftSubsectionsForDataFlow) || Components.Num() < 2) { return; }
	const int32 Count = Components.Num();
	struct FRequirement
	{
		int32 Source{ INDEX_NONE };
		int32 Target{ INDEX_NONE };
		double Distance{ 0.0 };
		int32 SourceNode{ INDEX_NONE };
		int32 TargetNode{ INDEX_NONE };
	};
	TArray<FRequirement> Requirements;
	TArray<TArray<int32>> Successors;
	Successors.SetNum(Count);
	// Bound events, by event subsection: the subsections that bind them.
	TArray<TArray<int32>> Binders;
	Binders.SetNum(Count);
	if (Settings.bBoundEventsFollowBinder)
	{
		for (const FDataEdgeState& Edge : DataEdges)
		{
			if (IsBoundEventEdge(Edge))
			{
				Binders[Nodes[Edge.SourceNode].Component].AddUnique(Nodes[Edge.TargetNode].Component);
			}
		}
	}
	// The event hangs under its binder only when every subsection between them is another event it binds.
	const auto HangsUnder = [&Binders](const int32 Event, const int32 Binder)
	{
		if (Event <= Binder) { return false; }
		for (int32 Between = Binder + 1; Between < Event; ++Between)
		{
			if (!Binders[Between].Contains(Binder)) { return false; }
		}
		return true;
	};
	for (const FDataEdgeState& Edge : DataEdges)
	{
		const FNodeState& Source = Nodes[Edge.SourceNode];
		const FNodeState& Target = Nodes[Edge.TargetNode];
		if (!Components.IsValidIndex(Source.Component) || !Components.IsValidIndex(Target.Component)
			|| Source.Component == Target.Component)
		{
			continue;
		}
		// A bound event read after its binder moves right until it ends one cell left of the Bind node.
		if (Settings.bBoundEventsFollowBinder && IsBoundEventEdge(Edge) && HangsUnder(Source.Component, Target.Component))
		{
			Requirements.Add(
				FRequirement{
					Target.Component,
					Source.Component,
					Target.Position.X - LayoutCell() - (Source.Position.X + Source.Snapshot.Size.X),
					Edge.TargetNode,
					Edge.SourceNode,
				}
			);
			continue;
		}
		Requirements.Add(
			FRequirement{
				Source.Component,
				Target.Component,
				Source.Position.X + Source.Snapshot.Size.X + LayoutCell() - Target.Position.X,
				Edge.SourceNode,
				Edge.TargetNode,
			}
		);
		Successors[Source.Component].AddUnique(Target.Component);
	}
	if (Requirements.IsEmpty()) { return; }

	TArray<TBitArray<>> Reaches;
	Reaches.SetNum(Count);
	for (int32 Start = 0; Start < Count; ++Start)
	{
		Reaches[Start].Init(false, Count);
		TArray<int32> Pending = Successors[Start];
		while (!Pending.IsEmpty())
		{
			const int32 Next = Pending.Pop(EAllowShrinking::No);
			if (Reaches[Start][Next]) { continue; }
			Reaches[Start][Next] = true;
			Pending.Append(Successors[Next]);
		}
	}
	// A wire between subsections that reach each other closes a loop when it points up the page;
	// dropping exactly those leaves an acyclic set, so longest-path relaxation settles in Count passes.
	TArray<double> Shifts;
	Shifts.Init(0.0, Count);
	TArray<const FRequirement*> Binding;
	Binding.Init(nullptr, Count);
	for (int32 Pass = 0; Pass < Count; ++Pass)
	{
		bool bChanged = false;
		for (const FRequirement& Requirement : Requirements)
		{
			if (Requirement.Source > Requirement.Target && Reaches[Requirement.Target][Requirement.Source])
			{
				continue;
			}
			const double Required = SnapUp(Shifts[Requirement.Source] + Requirement.Distance, LayoutCell());
			if (Required > Shifts[Requirement.Target] + UE_DOUBLE_KINDA_SMALL_NUMBER)
			{
				Shifts[Requirement.Target] = Required;
				Binding[Requirement.Target] = &Requirement;
				bChanged = true;
			}
		}
		if (!bChanged) { break; }
	}
	for (int32 ComponentIndex = 0; ComponentIndex < Count; ++ComponentIndex)
	{
		if (Shifts[ComponentIndex] <= 0.0) { continue; }
		FComponentState& Component = Components[ComponentIndex];
		if (const FRequirement* Reason = Binding[ComponentIndex])
		{
			const FString& Root = Component.AnchorNode != INDEX_NONE ? Nodes[Component.AnchorNode].Snapshot.Key.Value
																	 : Component.StableKey;
			AddDiagnostic(
				EDiagnosticSeverity::Information,
				EDiagnosticCode::SubsectionShiftedForDataFlow,
				Root,
				FString::Printf(
					TEXT("Data-flow shift: subsection %d (%s) moved right %.0f so '%s' reads '%s' from subsection %d forward."),
					ComponentIndex,
					*Root,
					Shifts[ComponentIndex],
					*Nodes[Reason->TargetNode].Snapshot.Key.Value,
					*Nodes[Reason->SourceNode].Snapshot.Key.Value,
					Reason->Source
				)
			);
		}
		for (const int32 NodeIndex : Component.Nodes)
		{
			Nodes[NodeIndex].Position.X += Shifts[ComponentIndex];
		}
		for (const int32 VertexIndex : Component.Vertices)
		{
			Vertices[VertexIndex].Position.X += Shifts[ComponentIndex];
		}
		Component.PackedOffset.X += Shifts[ComponentIndex];
	}
}

void FLayoutBuilder::BuildResult()
{
	for (const FNodeState& Node : Nodes)
	{
		Plan.Nodes.Add(FPlannedNodePosition{ Node.Snapshot.Key, Node.Position, Node.Component, Node.Rank, Node.Order });
		if (Node.Snapshot.bHasOriginalPosition)
		{
			Plan.Statistics.TotalNodeDisplacement += (Node.Position - Node.Snapshot.OriginalPosition).Size();
		}
	}
	const bool bColumnEdges = UsesDocumentRule(Settings.bColumnEdgeRouteWaypoints);
	if (bColumnEdges)
	{
		for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
		{
			const FComponentState& Component = Components[ComponentIndex];
			for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
			{
				FPlannedColumn Column;
				Column.ComponentIndex = ComponentIndex;
				Column.Rank = Rank;
				bool bHasNode = false;
				for (const int32 VertexIndex : Component.Layers[Rank])
				{
					const FVertexState& Vertex = Vertices[VertexIndex];
					if (Vertex.bVirtual) { continue; }
					Column.Left = bHasNode ? FMath::Min(Column.Left, Vertex.Position.X) : Vertex.Position.X;
					Column.Right = bHasNode ? FMath::Max(Column.Right, Vertex.Position.X + Vertex.Size.X)
											: Vertex.Position.X + Vertex.Size.X;
					bHasNode = true;
				}
				if (bHasNode) { Plan.Columns.Add(Column); }
			}
		}
	}
	for (const FExecutionEdgeState& Edge : ExecutionEdges)
	{
		FPlannedEdgeRoute Route;
		Route.Edge = Edge.Snapshot.Key;
		for (int32 ChainIndex = 1; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
		{
			const FVertexState& Virtual = Vertices[Edge.Chain[ChainIndex]];
			Route.Waypoints.Add(Virtual.Position);
			if (!bColumnEdges) { continue; }
			// The first waypoint already sits on the spanned column's input edge; add its output
			// edge so a reroute frames every node the wire passes.
			double ColumnWidth = 0.0;
			for (const int32 VertexIndex : Components[Virtual.Component].Layers[Virtual.Rank])
			{
				if (!Vertices[VertexIndex].bVirtual)
				{
					ColumnWidth = FMath::Max(ColumnWidth, Vertices[VertexIndex].Size.X);
				}
			}
			if (ColumnWidth > 0.0)
			{
				Route.Waypoints.Add(FVector2D{ Virtual.Position.X + ColumnWidth, Virtual.Position.Y });
			}
		}
		if (!Route.Waypoints.IsEmpty()) { Plan.ExecutionRoutes.Add(MoveTemp(Route)); }
	}
	Plan.Diagnostics.Sort(
		[](const FLayoutDiagnostic& A, const FLayoutDiagnostic& B)
		{
			if (A.Severity != B.Severity) { return A.Severity < B.Severity; }
			if (A.Code != B.Code) { return A.Code < B.Code; }
			if (!StableEqual(A.SubjectKey, B.SubjectKey)) { return StableLess(A.SubjectKey, B.SubjectKey); }
			return StableLess(A.Message, B.Message);
		}
	);
	Plan.Statistics.AcceptedNodeCount = Nodes.Num();
	Plan.Statistics.AcceptedExecutionEdgeCount = ExecutionEdges.Num();
	Plan.Statistics.AcceptedDataEdgeCount = DataEdges.Num();
	Plan.Statistics.ComponentCount = Components.Num();
	for (const FComponentState& Component : Components)
	{
		Plan.Statistics.AuthoredComponentCount += Component.bHasAuthoredAnchor ? 1 : 0;
	}
}

FLayoutPlan FLayoutBuilder::Build()
{
	SanitizeSettings();
	BuildNodes();
	BuildEdges();
	BuildComponents();
	BuildExecutionSccs();
	RankExecutionSccs();
	RankLoopBodies();
	BuildExecutionVertices();
	BuildBranchConstraints();
	BuildSliceKeys();
	BuildJoinLaneConstraints();
	OrderExecutionLayers();
	BuildInputStacks();
	PlaceExecutionLayers();
	PlaceDataNodesAndSlices();
	TuckCommentDataIslands();
	PackComponents();
	ShiftSubsectionsForDataFlow();
	BuildResult();
	return MoveTemp(Plan);
}
} // namespace Private

double ResolveMajorGridAlignedCellSize(const double RequestedCellSize, const double FineGridSize, const double MajorRulePeriod)
{
	const double SafeFineGridSize = FMath::IsFinite(FineGridSize) ? FMath::Max(1.0, FineGridSize) : 1.0;
	const double SafeRulePeriod =
		FMath::IsFinite(MajorRulePeriod) ? FMath::Max(1.0, FMath::RoundToDouble(MajorRulePeriod)) : 1.0;
	const double SafeRequestedCellSize = FMath::IsFinite(RequestedCellSize) ? FMath::Max(1.0, RequestedCellSize)
																			: SafeFineGridSize * SafeRulePeriod;
	return Private::SnapUp(SafeRequestedCellSize, SafeFineGridSize * SafeRulePeriod);
}

int32 ResolveEntryPointPriority(const EEntryPointKind Kind, const FStringView MemberName)
{
	if (Kind == EEntryPointKind::FunctionEntry) { return EntryPointPriority::FunctionEntry; }
	if (Kind != EEntryPointKind::OverrideEvent) { return EntryPointPriority::Event; }

	// Native BlueprintImplementableEvent names (AActor, UActorComponent, UUserWidget, UAnimInstance),
	// listed in runtime order within each band. Member names are FNames, so matching ignores case.
	struct FLifecycleEvent
	{
		const TCHAR* Name;
		int32 Priority;
	};
	static constexpr FLifecycleEvent LifecycleEvents[] = {
		{ TEXT("OnInitialized"),                EntryPointPriority::Initialize      },
		{ TEXT("BlueprintInitializeAnimation"), EntryPointPriority::Initialize + 1  },
		{ TEXT("PreConstruct"),                 EntryPointPriority::Initialize + 10 },
		{ TEXT("Construct"),                    EntryPointPriority::Initialize + 20 },
		{ TEXT("ReceiveBeginPlay"),             EntryPointPriority::BeginPlay       },
		{ TEXT("BlueprintBeginPlay"),           EntryPointPriority::BeginPlay       },
		{ TEXT("ReceiveTick"),                  EntryPointPriority::Tick            },
		{ TEXT("Tick"),						 EntryPointPriority::Tick            },
		{ TEXT("BlueprintUpdateAnimation"),     EntryPointPriority::Tick            },
		{ TEXT("ReceiveEndPlay"),               EntryPointPriority::End             },
		{ TEXT("Destruct"),                     EntryPointPriority::End + 10        },
		{ TEXT("ReceiveDestroyed"),             EntryPointPriority::End + 20        },
	};
	for (const FLifecycleEvent& Event : LifecycleEvents)
	{
		if (MemberName.Equals(Event.Name, ESearchCase::IgnoreCase)) { return Event.Priority; }
	}
	return EntryPointPriority::Event;
}

FLayoutPlan BuildLayout(const FGraphSnapshot& Snapshot, const FLayoutSettings& Settings)
{ return Private::FLayoutBuilder{ Snapshot, Settings }.Build(); }
} // namespace GraphFormatter::K2Layout
