/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2LayoutCore.h"

#include "Algo/AllOf.h"
#include "Algo/NoneOf.h"
#include "Algo/Sort.h"
#include "Algo/Transform.h"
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
FString SliceKeyString(const int32 Component, const TArray<int32>& Key)
{
	FString Text = FString::Printf(TEXT("%d:"), Component);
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
	int32 ProviderAnchor{ INDEX_NONE };
	int32 StackOwner{ INDEX_NONE };
	TArray<int32> StackChildren;
	FVector2D StackOffset{ FVector2D::ZeroVector };
	FVector2D StackBlock{ FVector2D::ZeroVector };
	double StackAbove{ 0.0 };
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
	TArray<int32> Chain;
	int32 EndHop{ INDEX_NONE };
	bool bUpperReader{ false };
};

enum class EDataLaneSide : uint8
{
	Free,
	Up,
	Down,
};

struct FDataChainState
{
	int32 SourceNode{ INDEX_NONE };
	int32 SourcePort{ INDEX_NONE };
	int32 LastRank{ INDEX_NONE };
	TArray<int32> Edges;
	TArray<int32> Vertices;
	TArray<int32> Hops;
	TArray<int32> EndHopPreference;
	EDataLaneSide Side{ EDataLaneSide::Free };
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
	double Above{ 0.0 };
	FVector2D OriginalPosition{ FVector2D::ZeroVector };
	bool bVirtual{ false };
	bool bHasOriginalPosition{ false };
	bool bData{ false };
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
	int32 DataChain{ INDEX_NONE };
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
	int32 AnchorNode{ INDEX_NONE };
	FVector2D AuthoredAnchor{ FVector2D::ZeroVector };
	bool bHasAuthoredAnchor{ false };
	TArray<int32> Roots;
	int32 LifecyclePriority{ EntryPointPriority::Event };
};

enum class EBlockClaims : uint8
{
	ExecutionAndData,
	ExecutionOnly,
	ExecutionAndDataWithoutEndHops,
};

enum class EHopClaim : uint8
{
	Claimed,
	Taken,
};

struct FSegmentClaims
{
	explicit FSegmentClaims(const int32 VertexCount)
	{
		Incoming.Init(INDEX_NONE, VertexCount);
		Outgoing.Init(INDEX_NONE, VertexCount);
	}

	void Claim(const int32 SegmentIndex, const int32 Source, const int32 Target)
	{
		Outgoing[Source] = SegmentIndex;
		Incoming[Target] = SegmentIndex;
	}

	TArray<int32> Incoming;
	TArray<int32> Outgoing;
};

class FDisjointSets
{
public:
	explicit FDisjointSets(const int32 Count)
	{
		Parent.SetNum(Count);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Parent[Index] = Index;
		}
	}

	[[nodiscard]]
	int32 Find(int32 Index)
	{
		while (Parent[Index] != Index)
		{
			Parent[Index] = Parent[Parent[Index]];
			Index = Parent[Index];
		}
		return Index;
	}

	void Attach(const int32 Root, const int32 NewParent) { Parent[Root] = NewParent; }

private:
	TArray<int32> Parent;
};

class FCommentBands
{
public:
	FCommentBands(const TConstArrayView<int32> Order, const int32 ComponentCount)
		: Sets(ComponentCount)
	{
		Position.SetNum(ComponentCount);
		for (int32 Rank = 0; Rank < Order.Num(); ++Rank)
		{
			Position[Order[Rank]] = Rank;
		}
	}

	void Join(const int32 A, const int32 B)
	{
		const int32 RootA = Sets.Find(A);
		const int32 RootB = Sets.Find(B);
		if (RootA == RootB) { return; }
		if (Position[RootA] < Position[RootB]) { Sets.Attach(RootB, RootA); }
		else
		{
			Sets.Attach(RootA, RootB);
		}
	}

	void JoinDataOnly(const int32 FirstExecution, const int32 Component)
	{
		if (JoinedDataOnly.Contains(Component)) { return; }
		JoinedDataOnly.Add(Component);
		Join(FirstExecution, Component);
	}

	[[nodiscard]]
	TArray<int32> SortedByPosition(TArray<int32> ComponentIndices) const
	{
		ComponentIndices.Sort([this](const int32 A, const int32 B) { return Position[A] < Position[B]; });
		return ComponentIndices;
	}

	[[nodiscard]]
	TArray<int32> Emit(const TConstArrayView<int32> Order)
	{
		TMap<int32, TArray<int32>> LeadersByRoot;
		TMap<int32, TArray<int32>> FollowersByRoot;
		for (const int32 ComponentIndex : Order)
		{
			TMap<int32, TArray<int32>>& Bucket = JoinedDataOnly.Contains(ComponentIndex) ? FollowersByRoot : LeadersByRoot;
			Bucket.FindOrAdd(Sets.Find(ComponentIndex)).Add(ComponentIndex);
		}
		TArray<int32> Grouped;
		Grouped.Reserve(Order.Num());
		TSet<int32> EmittedRoots;
		for (const int32 ComponentIndex : Order)
		{
			const int32 Root = Sets.Find(ComponentIndex);
			if (EmittedRoots.Contains(Root) || JoinedDataOnly.Contains(ComponentIndex)) { continue; }
			EmittedRoots.Add(Root);
			Grouped.Append(LeadersByRoot.FindChecked(Root));
			if (const TArray<int32>* Followers = FollowersByRoot.Find(Root)) { Grouped.Append(*Followers); }
		}
		return Grouped;
	}

private:
	FDisjointSets Sets;
	TArray<int32> Position;
	TSet<int32> JoinedDataOnly;
};

constexpr double MinimumSharedRowWidthCells = 8.0;

struct FCellPackState
{
	double PreviousBandBottom{ 0.0 };
	bool bHasPreviousBand{ false };
	double DocumentRight{ 0.0 };
	double RowTop{ 0.0 };
	double RowRight{ 0.0 };
	bool bRowOpen{ false };
};

[[nodiscard]]
bool HasAnyWire(const FNodeState& Node)
{
	return !Node.ExecutionIn.IsEmpty() || !Node.ExecutionOut.IsEmpty() || !Node.DataIn.IsEmpty()
		|| !Node.DataOut.IsEmpty();
}

[[nodiscard]]
bool IsEmptyComponent(const FComponentState& Component)
{ return Component.Nodes.IsEmpty() && Component.Vertices.IsEmpty(); }

struct FCommentIslands
{
	int32 Leader{ INDEX_NONE };
	TArray<int32> Islands;
};

class FSlotCrossings
{
public:
	explicit FSlotCrossings(const int32 InSlotCount)
		: SlotCount(InSlotCount)
	{ Delta.Init(0, SlotCount + 1); }

	void AddBefore(const int32 Order) { AddRange(0, Order); }

	void AddAfter(const int32 Order) { AddRange(Order + 1, SlotCount - 1); }

	[[nodiscard]]
	int64 DeltaAt(const int32 Slot) const
	{ return Delta[Slot]; }

	[[nodiscard]]
	int32 Count() const
	{ return SlotCount; }

private:
	void AddRange(const int32 First, const int32 Last)
	{
		++Delta[First];
		--Delta[Last + 1];
	}

	int32 SlotCount{ 0 };
	TArray<int64> Delta;
};

struct FDummySlotScan
{
	FSlotCrossings Crossings;
	double DesiredSum{ 0.0 };
	int32 DesiredCount{ 0 };

	explicit FDummySlotScan(const int32 SlotCount)
		: Crossings(SlotCount)
	{
	}

	void AddDesired(const double Fraction)
	{
		DesiredSum += Fraction;
		++DesiredCount;
	}

	[[nodiscard]]
	double DesiredSlot() const
	{
		const double LastSlot = static_cast<double>(Crossings.Count() - 1);
		return DesiredCount > 0 ? DesiredSum / static_cast<double>(DesiredCount) * LastSlot : LastSlot;
	}
};

[[nodiscard]]
bool PortEndpointLess(const int32 OrderA, const int32 PortA, const int32 OrderB, const int32 PortB)
{ return OrderA != OrderB ? OrderA < OrderB : PortA < PortB; }

[[nodiscard]]
int32 LaneLockOf(const TMap<int32, int32>& LaneLocks, const int32 VertexIndex)
{
	const int32* Lock = LaneLocks.Find(VertexIndex);
	return Lock != nullptr ? *Lock : INDEX_NONE;
}

[[nodiscard]]
bool SplitsLockedLane(const TArray<int32>& Layer, const int32 Slot, const TMap<int32, int32>& LaneLocks)
{
	if (Slot <= 0 || Slot >= Layer.Num()) { return false; }
	const int32 Lock = LaneLockOf(LaneLocks, Layer[Slot - 1]);
	return Lock != INDEX_NONE && Lock == LaneLockOf(LaneLocks, Layer[Slot]);
}

struct FAnchoredDummy
{
	int32 Dummy{ INDEX_NONE };
	int32 Spine{ INDEX_NONE };
	int32 SourceRank{ 0 };
	int32 Chain{ INDEX_NONE };
};

struct FRankAnchors
{
	TArray<FAnchoredDummy> Up;
	TArray<FAnchoredDummy> Down;
	TArray<int32> Free;
};

struct FDummyAnchors
{
	TMap<int32, int32> LaneLocks;
	TArray<TArray<int32>> FreeByRank;
};

struct FBundleTally
{
	TArray<int32> Size;
	TArray<bool> AllUpper;
};

struct FDataFlowRequirement
{
	FShiftConstraint Constraint;
	int32 SourceNode{ INDEX_NONE };
	int32 TargetNode{ INDEX_NONE };
};

enum class EShiftRelax : uint8
{
	Settled,
	Changed,
};

enum class ELayoutCellCheck : uint8
{
	Valid,
	Rejected,
};

enum class EWalkState : uint8
{
	Open,
	Closed,
};

struct FForwardExecutionGraph
{
	TArray<TArray<int32>> Out;
	TArray<int32> InDegree;
};

[[nodiscard]]
TArray<int32> SetBitIndices(const TBitArray<>& Bits)
{
	TArray<int32> Indices;
	for (int32 Index = 0; Index < Bits.Num(); ++Index)
	{
		if (Bits[Index]) { Indices.Add(Index); }
	}
	return Indices;
}

class FBlockOrderGraph
{
public:
	explicit FBlockOrderGraph(const int32 BlockCount)
	{
		Out.SetNum(BlockCount);
		InDegree.Init(0, BlockCount);
	}

	void AddPair(const int32 BeforeBlock, const int32 AfterBlock)
	{
		if (BeforeBlock == AfterBlock) { return; }
		const uint64 Pair = static_cast<uint64>(static_cast<uint32>(BeforeBlock)) << 32 | static_cast<uint32>(AfterBlock);
		if (SeenPairs.Contains(Pair)) { return; }
		SeenPairs.Add(Pair);
		Out[BeforeBlock].Add(AfterBlock);
		++InDegree[AfterBlock];
	}

	[[nodiscard]]
	TArray<int32> Roots() const
	{
		TArray<int32> Result;
		for (int32 BlockIndex = 0; BlockIndex < InDegree.Num(); ++BlockIndex)
		{
			if (InDegree[BlockIndex] == 0) { Result.Add(BlockIndex); }
		}
		return Result;
	}

	[[nodiscard]]
	bool IsAcyclic() const
	{
		TArray<int32> Remaining = InDegree;
		TArray<int32> Stack = Roots();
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
		return Visited == InDegree.Num();
	}

	[[nodiscard]]
	TArray<int32> BlocksOnOrBetweenCycles() const
	{
		TBitArray<> Remaining(true, Out.Num());
		TrimSources(Remaining);
		TrimSinks(Remaining);
		return SetBitIndices(Remaining);
	}

	[[nodiscard]]
	const TArray<int32>& Successors(const int32 BlockIndex) const
	{ return Out[BlockIndex]; }

	[[nodiscard]]
	const TArray<int32>& InDegrees() const
	{ return InDegree; }

private:
	void TrimSources(TBitArray<>& Remaining) const
	{
		TArray<int32> Degree = InDegree;
		TArray<int32> Stack = Roots();
		while (!Stack.IsEmpty())
		{
			const int32 BlockIndex = Stack.Pop(EAllowShrinking::No);
			Remaining[BlockIndex] = false;
			for (const int32 Target : Out[BlockIndex])
			{
				if (--Degree[Target] == 0) { Stack.Add(Target); }
			}
		}
	}

	void TrimSinks(TBitArray<>& Remaining) const
	{
		const TArray<TArray<int32>> In = Predecessors();
		TArray<int32> OutDegree = RemainingOutDegrees(Remaining);
		TArray<int32> Stack;
		for (int32 BlockIndex = 0; BlockIndex < Out.Num(); ++BlockIndex)
		{
			if (Remaining[BlockIndex] && OutDegree[BlockIndex] == 0) { Stack.Add(BlockIndex); }
		}
		while (!Stack.IsEmpty())
		{
			const int32 BlockIndex = Stack.Pop(EAllowShrinking::No);
			Remaining[BlockIndex] = false;
			for (const int32 Source : In[BlockIndex])
			{
				if (Remaining[Source] && --OutDegree[Source] == 0) { Stack.Add(Source); }
			}
		}
	}

	[[nodiscard]]
	TArray<TArray<int32>> Predecessors() const
	{
		TArray<TArray<int32>> In;
		In.SetNum(Out.Num());
		for (int32 BlockIndex = 0; BlockIndex < Out.Num(); ++BlockIndex)
		{
			for (const int32 Target : Out[BlockIndex])
			{
				In[Target].Add(BlockIndex);
			}
		}
		return In;
	}

	[[nodiscard]]
	TArray<int32> RemainingOutDegrees(const TBitArray<>& Remaining) const
	{
		TArray<int32> OutDegree;
		OutDegree.Init(0, Out.Num());
		for (int32 BlockIndex = 0; BlockIndex < Out.Num(); ++BlockIndex)
		{
			if (!Remaining[BlockIndex]) { continue; }
			for (const int32 Target : Out[BlockIndex])
			{
				OutDegree[BlockIndex] += Remaining[Target] ? 1 : 0;
			}
		}
		return OutDegree;
	}

	TArray<TArray<int32>> Out;
	TArray<int32> InDegree;
	TSet<uint64> SeenPairs;
};

[[nodiscard]]
TArray<int32> SortedByDesiredOrder(TArray<int32> BlockIndices, const TArray<FAlignmentBlock>& Blocks)
{
	BlockIndices.Sort(
		[&Blocks](const int32 A, const int32 B)
		{
			if (Blocks[A].DesiredOrder != Blocks[B].DesiredOrder)
			{
				return Blocks[A].DesiredOrder < Blocks[B].DesiredOrder;
			}
			return StableLess(Blocks[A].StableKey, Blocks[B].StableKey);
		}
	);
	return BlockIndices;
}

[[nodiscard]]
TArray<int32> TopologicalBlockOrder(const FBlockOrderGraph& Graph, const TArray<FAlignmentBlock>& Blocks)
{
	TArray<int32> InDegree = Graph.InDegrees();
	TArray<int32> Ready = Graph.Roots();
	TArray<int32> Ordered;
	while (!Ready.IsEmpty())
	{
		Ready = SortedByDesiredOrder(MoveTemp(Ready), Blocks);
		const int32 BlockIndex = Ready[0];
		Ready.RemoveAt(0, 1, EAllowShrinking::No);
		Ordered.Add(BlockIndex);
		for (const int32 Target : Graph.Successors(BlockIndex))
		{
			if (--InDegree[Target] == 0) { Ready.Add(Target); }
		}
	}
	return Ordered;
}

[[nodiscard]]
TArray<int32> UnorderedBlocks(const TArray<int32>& Ordered, const TArray<FAlignmentBlock>& Blocks)
{
	TArray<int32> Remaining;
	for (int32 BlockIndex = 0; BlockIndex < Blocks.Num(); ++BlockIndex)
	{
		if (!Ordered.Contains(BlockIndex)) { Remaining.Add(BlockIndex); }
	}
	return SortedByDesiredOrder(MoveTemp(Remaining), Blocks);
}

void AssignGlobalOrder(TArray<FAlignmentBlock>& Blocks, const TArray<int32>& Ordered)
{
	for (int32 GlobalOrder = 0; GlobalOrder < Ordered.Num(); ++GlobalOrder)
	{
		Blocks[Ordered[GlobalOrder]].GlobalOrder = GlobalOrder;
	}
}

struct FJoinLanePoint
{
	int32 Vertex{ INDEX_NONE };
	TArray<int32> Scope;
	int32 Side{ 0 };
};

struct FJoinLanePoints
{
	TArray<FJoinLanePoint> Points;
	TSet<int32> PointVertices;
	TArray<int32> Heads;

	void Add(FJoinLanePoint&& Point)
	{
		PointVertices.Add(Point.Vertex);
		Points.Add(MoveTemp(Point));
	}
};

struct FJoinEntryWires
{
	int32 Scope{ 0 };
	TArray<TPair<int32, int32>> WirePoints;
};

struct FSparseOrderGraph
{
	TMap<int32, int32> InDegree;
	TMap<int32, TArray<int32>> Out;
};

[[nodiscard]]
bool IsOtherFirstOnLane(const int32 OtherSide, const int32 PointSide)
{ return (OtherSide == PointSide) == (PointSide > 0); }

[[nodiscard]]
int32 CountTopologicallyVisited(const TArray<int32>& Layer, FSparseOrderGraph Graph)
{
	TArray<int32> Ready;
	for (const int32 VertexIndex : Layer)
	{
		if (Graph.InDegree.FindChecked(VertexIndex) == 0) { Ready.Add(VertexIndex); }
	}
	int32 Visited = 0;
	while (!Ready.IsEmpty())
	{
		const int32 VertexIndex = Ready.Pop();
		++Visited;
		const TArray<int32>* Targets = Graph.Out.Find(VertexIndex);
		if (Targets == nullptr) { continue; }
		for (const int32 Target : *Targets)
		{
			if (--Graph.InDegree.FindChecked(Target) == 0) { Ready.Add(Target); }
		}
	}
	return Visited;
}

enum class EProviderSide : uint8
{
	Above,
	Below,
};

struct FPureWaveCandidate
{
	int32 Node{ INDEX_NONE };
	TArray<int32> Targets;
	int32 PrimaryTarget{ INDEX_NONE };
	int32 TargetPortOrder{ MAX_int32 };
	int64 ProviderColumnKey{ 0 };
	EProviderSide ProviderSide{ EProviderSide::Above };

	[[nodiscard]]
	bool HasSharedTargets() const
	{ return Targets.Num() > 1; }
};

enum class ESweepDirection : uint8
{
	Upward,
	Downward,
};

enum class EOrderingPrimaryMetric : uint8
{
	Barycenter,
	Median,
};

enum class ENeighbourSide : uint8
{
	Outgoing,
	Incoming,
};

enum class ESwapScanOrder : uint8
{
	Forward,
	Reverse,
};

enum class EDocumentRule : uint8
{
	BranchSlices,
	StackInputsFromConsumerTop,
	DataVirtualChains,
	OrderSubsectionsByLifecycle,
	RankLoopBodies,
	ColumnEdgeRouteWaypoints,
	SharedInputsAtFork,
	UnwiredNodesShareRow,
	ShiftSubsectionsForDataFlow,
};

enum class ELayerOrderConstraints : uint8
{
	Drop,
	Keep,
};

enum class EVertexAnchor : uint8
{
	Origin,
	Centre,
};

struct FRect
{
	double Left{ 0.0 };
	double Top{ 0.0 };
	double Right{ 0.0 };
	double Bottom{ 0.0 };
};

constexpr int32 MaxSliceJoinSteps = 32;

enum class ESliceSide : uint8
{
	Below,
	Above,
};

enum class ESliceMembership : uint8
{
	Inside,
	Leaving,
};

enum class ESliceCommentMode : uint8
{
	Ignore,
	Respect,
};

struct FSliceComments
{
	ESliceCommentMode Mode{ ESliceCommentMode::Ignore };
	double Padding{ 0.0 };
	TArray<TArray<int32>> NodeGroups;
};

struct FSliceMember
{
	int32 Node{ INDEX_NONE };
	int32 Vertex{ INDEX_NONE };
	TArray<int32> Key;
	int32 Join{ INDEX_NONE };
	ESliceMembership Membership{ ESliceMembership::Inside };
};

struct FSliceReader
{
	TConstArrayView<int32> Key;
	int32 Join{ INDEX_NONE };
	ESliceMembership Membership{ ESliceMembership::Inside };
};

struct FSliceFitWire
{
	int32 From{ INDEX_NONE };
	FVector2D FromOffset{ FVector2D::ZeroVector };
	int32 To{ INDEX_NONE };
	FVector2D ToOffset{ FVector2D::ZeroVector };
};

struct FSliceFitPath
{
	int32 SourceNode{ INDEX_NONE };
	int32 SourcePort{ INDEX_NONE };
	int32 TargetNode{ INDEX_NONE };
	int32 TargetPort{ INDEX_NONE };
	TConstArrayView<int32> Middle;
	EVertexAnchor MiddleAnchor{ EVertexAnchor::Origin };
};

struct FSliceMemberIndex
{
	TMap<int32, int32> NodeMembers;
	TMap<int32, int32> VertexMembers;
};

struct FSlotSides
{
	int32 AboveCount{ 0 };

	[[nodiscard]]
	bool IsAbove(const int32 Slot) const
	{ return Slot >= 1 && Slot <= AboveCount; }
};

struct FSliceSlot
{
	const TArray<int32>& Prefix;
	int32 Child{ INDEX_NONE };
	FSlotSides Sides;

	[[nodiscard]]
	int32 Depth() const
	{ return Prefix.Num(); }

	[[nodiscard]]
	ESliceSide Side() const
	{ return Sides.IsAbove(Child) ? ESliceSide::Above : ESliceSide::Below; }
};

[[nodiscard]]
FRect UnionRect(const FRect& A, const FRect& B)
{
	return FRect{
		FMath::Min(A.Left, B.Left), FMath::Min(A.Top, B.Top), FMath::Max(A.Right, B.Right), FMath::Max(A.Bottom, B.Bottom)
	};
}

[[nodiscard]]
FRect PadRect(const FRect& Rect, const double Padding)
{ return FRect{ Rect.Left - Padding, Rect.Top - Padding, Rect.Right + Padding, Rect.Bottom + Padding }; }

struct FSliceSpan
{
	double Left{ 0.0 };
	double Right{ 0.0 };
};

struct FSliceExtent
{
	TOptional<FRect> Bounds;
	TOptional<FSliceSpan> OwnWidth;
	TArray<int32> Groups;
	TBitArray<> InSlice;

	void AddSliceRect(const FRect& Rect) { Bounds = Bounds.IsSet() ? UnionRect(Bounds.GetValue(), Rect) : Rect; }

	void AddOwnWidth(const FRect& Rect)
	{
		if (!OwnWidth.IsSet())
		{
			OwnWidth = FSliceSpan{ Rect.Left, Rect.Right };
			return;
		}
		OwnWidth = FSliceSpan{ FMath::Min(OwnWidth->Left, Rect.Left), FMath::Max(OwnWidth->Right, Rect.Right) };
	}

	void NarrowToOwnWidth()
	{
		if (!Bounds.IsSet() || !OwnWidth.IsSet()) { return; }
		Bounds->Left = OwnWidth->Left;
		Bounds->Right = OwnWidth->Right;
	}
};

struct FSliceNeighbours
{
	TArray<const FSliceMember*> Placed;
	TBitArray<> InPlaced;
	TMap<int32, FRect> ForeignFrames;
};

struct FSliceFitItems
{
	TArray<FRect> Items;
	TArray<TPair<int32, FRect>> Frames;
};

struct FSliceNeighbourBox
{
	FRect Rect;
	double Reach{ 0.0 };
};

struct FSliceEdge
{
	ESliceSide Side{ ESliceSide::Below };
	TOptional<double> Value;

	void Add(const double Candidate)
	{
		if (!Value.IsSet())
		{
			Value = Candidate;
			return;
		}
		Value = Side == ESliceSide::Above ? FMath::Min(Value.GetValue(), Candidate)
										  : FMath::Max(Value.GetValue(), Candidate);
	}
};

[[nodiscard]]
bool AreRectsApart(const FRect& A, const FRect& B, const double Clearance)
{
	const bool bApartX = A.Right + Clearance <= B.Left || B.Right + Clearance <= A.Left;
	const bool bApartY = A.Bottom + Clearance <= B.Top || B.Bottom + Clearance <= A.Top;
	return bApartX || bApartY;
}

[[nodiscard]]
bool IsClearInX(const FSliceNeighbourBox& Other, const FRect& Own, const double Clearance)
{
	return Other.Rect.Right + Clearance <= Own.Left - Other.Reach || Own.Right + Other.Reach + Clearance <= Other.Rect.Left;
}

[[nodiscard]]
double FitEdgeValue(const ESliceSide Side, const FSliceNeighbourBox& Other, const FRect& Own, const FRect& Slice)
{
	if (Side == ESliceSide::Above) { return Other.Rect.Top - Other.Reach + (Slice.Bottom - Own.Bottom); }
	return Other.Rect.Bottom + Other.Reach - (Own.Top - Slice.Top);
}

[[nodiscard]]
double WholeSliceEdgeValue(const ESliceSide Side, const FSliceNeighbourBox& Other)
{ return Side == ESliceSide::Above ? Other.Rect.Top - Other.Reach : Other.Rect.Bottom + Other.Reach; }

[[nodiscard]]
int32 SharedPrefixLength(const TConstArrayView<int32> A, const TConstArrayView<int32> B)
{
	int32 Shared = 0;
	while (Shared < A.Num() && Shared < B.Num() && A[Shared] == B[Shared])
	{
		++Shared;
	}
	return Shared;
}

[[nodiscard]]
TConstArrayView<int32> ChainMiddle(const TArray<int32>& Chain)
{ return Chain.Num() > 2 ? TConstArrayView<int32>(Chain).Slice(1, Chain.Num() - 2) : TConstArrayView<int32>(); }

template<typename EdgeType>
[[nodiscard]]
FSliceFitPath MakeFitPath(const EdgeType& Edge, const EVertexAnchor MiddleAnchor)
{
	return FSliceFitPath{ Edge.SourceNode, Edge.SourcePort,         Edge.TargetNode,
						  Edge.TargetPort, ChainMiddle(Edge.Chain), MiddleAnchor };
}

[[nodiscard]]
ESliceMembership WireMembership(const TArray<int32>& SourceKey, const TArray<int32>& TargetKey)
{ return SliceKeyHasPrefix(TargetKey, SourceKey) ? ESliceMembership::Inside : ESliceMembership::Leaving; }

[[nodiscard]]
FSliceMember MergeReaders(const int32 Vertex, const TConstArrayView<FSliceReader> Readers)
{
	FSliceMember Member{ INDEX_NONE, Vertex, {}, INDEX_NONE, ESliceMembership::Leaving };
	if (Readers.IsEmpty()) { return Member; }
	Member.Key = TArray<int32>(Readers[0].Key.GetData(), Readers[0].Key.Num());
	Member.Join = Readers[0].Join;
	for (const FSliceReader& Reader : Readers)
	{
		Member.Key.SetNum(SharedPrefixLength(Member.Key, Reader.Key));
		Member.Join = Member.Join == Reader.Join ? Member.Join : INDEX_NONE;
		if (Reader.Membership == ESliceMembership::Inside) { Member.Membership = ESliceMembership::Inside; }
	}
	return Member;
}

[[nodiscard]]
int32 SlotAtDepth(const FSliceMember& Member, const int32 Depth)
{ return Member.Key.Num() == Depth ? 0 : Member.Key[Depth]; }

[[nodiscard]]
bool IsInChildSlice(const FSliceMember& Member, const FSliceSlot& Slot)
{
	const int32 Depth = Slot.Depth();
	return Member.Key.Num() > Depth && Member.Key[Depth] == Slot.Child && SliceKeyHasPrefix(Member.Key, Slot.Prefix);
}

[[nodiscard]]
bool IsPlacedBeside(const FSliceMember& Member, const FSliceSlot& Slot)
{
	const int32 MemberSlot = SlotAtDepth(Member, Slot.Depth());
	if (MemberSlot == 0) { return true; }
	if (Slot.Side() == ESliceSide::Above) { return Slot.Sides.IsAbove(MemberSlot) && MemberSlot > Slot.Child; }
	return !Slot.Sides.IsAbove(MemberSlot) && MemberSlot < Slot.Child;
}

[[nodiscard]]
bool IsSliceNeighbour(const FSliceMember& Member, const FSliceSlot& Slot)
{
	if (!SliceKeyHasPrefix(Member.Key, Slot.Prefix)) { return false; }
	if (IsInChildSlice(Member, Slot)) { return false; }
	if (Member.Membership == ESliceMembership::Leaving) { return false; }
	return IsPlacedBeside(Member, Slot);
}

[[nodiscard]]
bool IsOutsideAnySliceComment(const TArray<int32>& MemberGroups, const TArray<int32>& SliceGroups)
{
	return SliceGroups.ContainsByPredicate([&MemberGroups](const int32 Group) { return !MemberGroups.Contains(Group); });
}

[[nodiscard]]
TArray<TArray<int32>> CollectSlicePrefixes(const TArray<FSliceMember>& Members)
{
	TArray<TArray<int32>> Prefixes;
	for (const FSliceMember& Member : Members)
	{
		for (int32 Length = 0; Length < Member.Key.Num(); ++Length)
		{
			TArray<int32> Prefix(Member.Key.GetData(), Length);
			if (!Prefixes.Contains(Prefix)) { Prefixes.Add(MoveTemp(Prefix)); }
		}
	}
	Prefixes.Sort([](const TArray<int32>& A, const TArray<int32>& B)
				  { return A.Num() != B.Num() ? A.Num() > B.Num() : SliceKeyLess(A, B); });
	return Prefixes;
}

[[nodiscard]]
TArray<int32> SliceChildIndices(const TArray<FSliceMember>& Members, const TArray<int32>& Prefix)
{
	const int32 Depth = Prefix.Num();
	TArray<int32> ChildIndices;
	for (const FSliceMember& Member : Members)
	{
		if (Member.Key.Num() > Depth && SliceKeyHasPrefix(Member.Key, Prefix))
		{
			ChildIndices.AddUnique(Member.Key[Depth]);
		}
	}
	ChildIndices.Sort();
	return ChildIndices;
}

[[nodiscard]]
TArray<int32> SliceSlotOrder(const TArray<int32>& ChildIndices, const FSlotSides& Sides)
{
	TArray<int32> SlotOrder;
	for (int32 SlotIndex = 1; SlotIndex < ChildIndices.Num(); ++SlotIndex)
	{
		if (!Sides.IsAbove(ChildIndices[SlotIndex])) { SlotOrder.Add(ChildIndices[SlotIndex]); }
	}
	for (int32 SlotIndex = ChildIndices.Num() - 1; SlotIndex >= 1; --SlotIndex)
	{
		if (Sides.IsAbove(ChildIndices[SlotIndex])) { SlotOrder.Add(ChildIndices[SlotIndex]); }
	}
	return SlotOrder;
}

struct FLayerOrderGraph
{
	TMap<int32, int32> DesiredOrder;
	TMap<int32, int32> InDegree;
	TMap<int32, TArray<int32>> Out;
};

struct FBlockStacking
{
	const FComponentState& Component;
	TArray<FAlignmentBlock>& Blocks;
	double Clearance = 0.0;
	double LaneRowSpacing = 0.0;
};

struct FBlockFloor
{
	int32 BlockIndex = INDEX_NONE;
	double BaseY = 0.0;
};

struct FEntryPortSearch
{
	TMap<int32, int32> LowestPortByNode;
	TArray<int32> Queue;
	TSet<int32> Reached;
};

struct FCrossingSegment
{
	uint64 SourceKey = 0;
	uint64 TargetKey = 0;
	int32 SegmentIndex = INDEX_NONE;
};

[[nodiscard]]
uint64 CrossingEndpointKey(const int32 Order, const int32 PortOrder)
{
	const uint32 BiasedOrder = static_cast<uint32>(Order) ^ 0x80000000U;
	const uint32 BiasedPort = static_cast<uint32>(PortOrder) ^ 0x80000000U;
	return static_cast<uint64>(BiasedOrder) << 32 | static_cast<uint64>(BiasedPort);
}

[[nodiscard]]
bool CrossingSegmentLess(const FCrossingSegment& Left, const FCrossingSegment& Right)
{
	if (Left.SourceKey != Right.SourceKey) { return Left.SourceKey < Right.SourceKey; }
	if (Left.TargetKey != Right.TargetKey) { return Left.TargetKey < Right.TargetKey; }
	return Left.SegmentIndex < Right.SegmentIndex;
}

[[nodiscard]]
TMap<uint64, int32> RankTargetKeys(const TArray<FCrossingSegment>& Segments)
{
	TArray<uint64> TargetKeys;
	TargetKeys.Reserve(Segments.Num());
	for (const FCrossingSegment& Segment : Segments)
	{
		TargetKeys.Add(Segment.TargetKey);
	}
	TargetKeys.Sort();
	TMap<uint64, int32> TargetRanks;
	for (const uint64 TargetKey : TargetKeys)
	{
		if (!TargetRanks.Contains(TargetKey)) { TargetRanks.Add(TargetKey, TargetRanks.Num()); }
	}
	return TargetRanks;
}

// https://en.wikipedia.org/wiki/Fenwick_tree
class FFenwickCounter
{
public:
	explicit FFenwickCounter(const int32 SlotCount) { Tree.Init(0, SlotCount + 1); }

	[[nodiscard]]
	int64 CountAtOrBelow(const int32 Slot) const
	{
		int64 Count = 0;
		for (int32 TreeIndex = Slot + 1; TreeIndex > 0; TreeIndex -= TreeIndex & -TreeIndex)
		{
			Count += Tree[TreeIndex];
		}
		return Count;
	}

	void Add(const int32 Slot)
	{
		for (int32 TreeIndex = Slot + 1; TreeIndex < Tree.Num(); TreeIndex += TreeIndex & -TreeIndex)
		{
			++Tree[TreeIndex];
		}
	}

private:
	TArray<int64> Tree;
};

class FCrossingTally
{
public:
	explicit FCrossingTally(const TArray<FCrossingSegment>& Segments)
		: TargetRanks(RankTargetKeys(Segments))
		, PlacedTargets(TargetRanks.Num())
	{
	}

	void AddSourceGroup(const TConstArrayView<FCrossingSegment> Group)
	{
		for (const FCrossingSegment& Segment : Group)
		{
			Crossings += PlacedCount - PlacedTargets.CountAtOrBelow(TargetRanks.FindChecked(Segment.TargetKey));
		}
		for (const FCrossingSegment& Segment : Group)
		{
			Place(Segment);
		}
	}

	[[nodiscard]]
	int64 Total() const
	{ return Crossings; }

private:
	void Place(const FCrossingSegment& Segment)
	{
		PlacedTargets.Add(TargetRanks.FindChecked(Segment.TargetKey));
		++PlacedCount;
	}

	TMap<uint64, int32> TargetRanks;
	FFenwickCounter PlacedTargets;
	int64 PlacedCount = 0;
	int64 Crossings = 0;
};

[[nodiscard]]
int32 SourceGroupEnd(const TArray<FCrossingSegment>& Segments, const int32 GroupBegin)
{
	int32 GroupEnd = GroupBegin + 1;
	while (GroupEnd < Segments.Num() && Segments[GroupEnd].SourceKey == Segments[GroupBegin].SourceKey)
	{
		++GroupEnd;
	}
	return GroupEnd;
}

[[nodiscard]]
int64 CountSortedSegmentCrossings(const TArray<FCrossingSegment>& Segments)
{
	FCrossingTally Tally(Segments);
	for (int32 GroupBegin = 0; GroupBegin < Segments.Num();)
	{
		const int32 GroupEnd = SourceGroupEnd(Segments, GroupBegin);
		Tally.AddSourceGroup(MakeConstArrayView(Segments).Slice(GroupBegin, GroupEnd - GroupBegin));
		GroupBegin = GroupEnd;
	}
	return Tally.Total();
}

[[nodiscard]]
TArray<TArray<int32>> ShiftConstraintSuccessors(const TConstArrayView<FShiftConstraint> Constraints, const int32 GroupCount)
{
	TArray<TArray<int32>> Successors;
	Successors.SetNum(GroupCount);
	for (const FShiftConstraint& Constraint : Constraints)
	{
		Successors[Constraint.Source].AddUnique(Constraint.Target);
	}
	return Successors;
}

[[nodiscard]]
TArray<TBitArray<>> GroupReachability(const TArray<TArray<int32>>& Successors)
{
	const int32 Count = Successors.Num();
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
	return Reaches;
}

enum class EShiftConstraintUse : uint8
{
	Apply,
	SkipClosesCycle,
};

[[nodiscard]]
EShiftConstraintUse ShiftConstraintUse(const FShiftConstraint& Constraint, const TArray<TBitArray<>>& Reaches)
{
	const bool bClosesCycle = Constraint.Source >= Constraint.Target && Reaches[Constraint.Target][Constraint.Source];
	return bClosesCycle ? EShiftConstraintUse::SkipClosesCycle : EShiftConstraintUse::Apply;
}

[[nodiscard]]
EShiftRelax RelaxShiftConstraints(
	const TConstArrayView<FShiftConstraint> Constraints,
	const TArray<TBitArray<>>& Reaches,
	const double Cell,
	FShiftSolution& Solution
)
{
	EShiftRelax Relax = EShiftRelax::Settled;
	for (int32 Index = 0; Index < Constraints.Num(); ++Index)
	{
		const FShiftConstraint& Constraint = Constraints[Index];
		if (ShiftConstraintUse(Constraint, Reaches) == EShiftConstraintUse::SkipClosesCycle) { continue; }
		const double Required = SnapUp(Solution.Shifts[Constraint.Source] + Constraint.Distance, Cell);
		if (Required > Solution.Shifts[Constraint.Target] + UE_DOUBLE_KINDA_SMALL_NUMBER)
		{
			Solution.Shifts[Constraint.Target] = Required;
			Solution.Binding[Constraint.Target] = Index;
			Relax = EShiftRelax::Changed;
		}
	}
	return Relax;
}

using FComponentLinks = TArray<TArray<int32>>;

struct FTarjanState
{
	explicit FTarjanState(const int32 NodeCount)
		: OnStack(false, NodeCount)
	{
		Indices.Init(INDEX_NONE, NodeCount);
		LowLinks.Init(INDEX_NONE, NodeCount);
	}

	int32 NextIndex = 0;
	TArray<int32> Indices;
	TArray<int32> LowLinks;
	TArray<int32> Stack;
	TBitArray<> OnStack;
	TArray<TArray<int32>> FoundSccs;
};

struct FComponentDataLinks
{
	FComponentLinks Providers;
	FComponentLinks Readers;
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
	[[nodiscard]]
	ELayoutCellCheck CheckLayoutCell();
	void SanitizeSettings();
	void BuildNodes();
	void BuildEdges();
	void BuildComponents();
	void BuildExecutionSubsectionComponents();
	template<typename EdgeType>
	[[nodiscard]]
	TArray<TArray<int32>> SortedNeighbours(const TArray<EdgeType>& Edges) const;
	[[nodiscard]]
	TArray<int32> NodesInReadingOrder() const;
	void FloodComponent(int32 StartNode, const TArray<TArray<int32>>& Neighbours);
	void AttachProvidersToNearestReader(TConstArrayView<int32> ReadingOrder);
	[[nodiscard]]
	TArray<int32> PlacedDataTargetsByDistance(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsNearerTarget(int32 Source, int32 A, int32 B) const;
	void FinishComponent(FComponentState& Component);
	[[nodiscard]]
	FString SmallestNodeKey(TConstArrayView<int32> ComponentNodes) const;
	[[nodiscard]]
	TArray<int32> ComponentLayoutOrder() const;
	[[nodiscard]]
	static bool AuthoredComponentLess(const FComponentState& Left, const FComponentState& Right);
	void ReorderComponents(TConstArrayView<int32> ComponentOrder);
	void ShareAuthoredAnchorX();
	[[nodiscard]]
	bool HasExecutionOutput(int32 NodeIndex) const;
	void BuildExecutionSccs();
	void RankExecutionSccs();
	void LinkSccs();
	[[nodiscard]]
	TArray<int32> SccsWithoutInputs() const;
	[[nodiscard]]
	bool IsFloatingStartScc(const FSccState& Scc) const;
	void RankSccsTopologically(TArray<int32> Ready);
	void PlaceFloatingStartsBesideReaders(TConstArrayView<int32> FloatingStarts);
	void CopySccRanksToNodes();
	void RankLoopBodies();
	[[nodiscard]]
	TSet<int32> FindLoopBackEdges() const;
	void AddSelfLoops(int32 NodeIndex, TSet<int32>& BackEdges) const;
	void AddSccBackEdges(const FSccState& Scc, TSet<int32>& BackEdges) const;
	[[nodiscard]]
	TArray<int32> SccEntries(const FSccState& Scc, int32 SccIndex) const;
	void WalkSccFrom(int32 Entry, int32 SccIndex, TMap<int32, EWalkState>& State, TSet<int32>& BackEdges) const;
	[[nodiscard]]
	TArray<int32> ExecutionOutInPortOrder(int32 NodeIndex) const;
	[[nodiscard]]
	bool ExecutionOutLess(int32 A, int32 B) const;
	[[nodiscard]]
	FForwardExecutionGraph ForwardExecutionGraph(const TSet<int32>& BackEdges) const;
	[[nodiscard]]
	TArray<int32> LongestPathRanks(const TArray<TArray<int32>>& Out, TArray<int32> InDegree) const;
	void PullFloatingStartsBesideReaders(const TArray<TArray<int32>>& Out, TArray<int32>& NodeRanks) const;
	[[nodiscard]]
	bool IsFloatingLoopStart(int32 NodeIndex, const TArray<TArray<int32>>& Out) const;
	[[nodiscard]]
	bool HasExecutionInput(int32 NodeIndex) const;
	void BuildExecutionVertices();
	void AddNodeVertices();
	void ChainExecutionEdge(int32 EdgeIndex);
	[[nodiscard]]
	int32 AddVirtualExecutionVertex(const FExecutionEdgeState& Edge, int32 SourceRank, int32 TargetRank, int32 Rank);
	void AddExecutionSegments(int32 EdgeIndex);
	void AssignVerticesToComponents();
	void BuildDataVirtualChains();
	void GroupLongDataEdgesBySourcePort();
	[[nodiscard]]
	bool NeedsDataVirtualChain(const FDataEdgeState& Edge) const;
	[[nodiscard]]
	int32 FindOrAddDataChain(TMap<uint64, int32>& ChainByPort, const FDataEdgeState& Edge);
	void AddEdgeToDataChain(int32 ChainIndex, int32 EdgeIndex);
	[[nodiscard]]
	bool DataChainLess(const FDataChainState& A, const FDataChainState& B) const;
	void ExpandDataChain(int32 ChainIndex);
	void AddVirtualVerticesToDataChain(int32 ChainIndex);
	void AddDataChainHops(int32 ChainIndex);
	int32 AddDataHop(int32 ChainIndex, int32 SourceVertex, int32 TargetVertex);
	void AttachDataEdgeToChain(int32 ChainIndex, int32 EdgeIndex);
	void BuildBranchConstraints();
	void OrderExecutionLayers();
	void OrderComponentLayers(FComponentState& Component);
	void KeepFewestCrossingSweeps(FComponentState& Component);
	void ApplySweepPair(FComponentState& Component, int32 Sweep);
	void ImproveBySwapPasses(FComponentState& Component);
	void BuildInputStacks();
	class FInputStackBuilder;
	void PlaceExecutionLayers();
	void PlacePureDataNodes();
	void PlaceStackedInputs();
	void PlaceDataNodesAndSlices();
	void BuildSliceKeys();
	void BuildComponentSliceKeys(const FComponentState& Component);
	[[nodiscard]]
	TArray<int32> ExecutionNodesByRank(const FComponentState& Component) const;
	void OfferSliceKey(TSet<int32>& Assigned, int32 NodeIndex, TArray<int32> Key);
	void AssignChildSliceKeys(int32 NodeIndex, TSet<int32>& Assigned);
	[[nodiscard]]
	int32 FindSpineChild(int32 NodeIndex, const TArray<int32>& Children) const;
	[[nodiscard]]
	TArray<int32> OrderedSliceChildren(int32 NodeIndex, const TArray<int32>& Key);
	void SeparateBranchSlices();
	class FBranchSliceSeparator;
	[[nodiscard]]
	FSliceComments CollectSliceComments() const;
	[[nodiscard]]
	TMap<int32, int32> BuildSliceJoins(const FComponentState& Component) const;
	[[nodiscard]]
	bool IsSliceAbove(int32 Component, const TArray<int32>& Key) const;
	[[nodiscard]]
	int32 OuterSliceSide(int32 Component, const TArray<int32>& Key, int32 FromDepth) const;
	void BuildJoinLaneConstraints();
	[[nodiscard]]
	TArray<int32> SortedSliceJoinHeads(const FComponentState& Component) const;
	[[nodiscard]]
	FJoinEntryWires JoinEntryWires(const FNodeState& Join) const;
	[[nodiscard]]
	FJoinLanePoints CollectJoinLanePoints(const FComponentState& Component) const;
	[[nodiscard]]
	TMap<int32, TArray<FOrderConstraint>> JoinLaneConstraintsByRank(
		const FComponentState& Component, const FJoinLanePoints& Lanes
	) const;
	[[nodiscard]]
	TOptional<FOrderConstraint> JoinLaneConstraint(const FJoinLanePoint& Point, int32 Other, const TSet<int32>& PointVertices) const;
	[[nodiscard]]
	FSparseOrderGraph LayerOrderGraph(const TArray<int32>& Layer, const TArray<FOrderConstraint>& Lane) const;
	void AppendAcyclicJoinLanes(const FComponentState& Component, const TMap<int32, TArray<FOrderConstraint>>& LanesByRank);
	void TuckCommentDataIslands();
	void TuckGroupIslands(const FCommentGroupSnapshot& Group);
	[[nodiscard]]
	TSet<int32> CommentMemberNodes(const FCommentGroupSnapshot& Group) const;
	[[nodiscard]]
	FCommentIslands CommentIslandsOf(const TSet<int32>& Members) const;
	[[nodiscard]]
	bool IsTuckableIsland(int32 IslandIndex, const TSet<int32>& Members) const;
	[[nodiscard]]
	bool IsLinkedOutsideComponent(int32 ComponentIndex) const;
	void TuckIsland(int32 IslandIndex, int32 Leader, const TSet<int32>& Members);
	[[nodiscard]]
	FRect PlacedNodeRect(int32 NodeIndex) const;
	[[nodiscard]]
	TOptional<FRect> HostMemberBounds(const FComponentState& Host, const TSet<int32>& Members) const;
	[[nodiscard]]
	TOptional<FVector2D> FirstFreeTuckDelta(
		const FComponentState& Island, const FComponentState& Host, const FRect& MemberBounds, const TSet<int32>& Members
	) const;
	[[nodiscard]]
	bool IsTuckBlocked(
		const FComponentState& Host, const TSet<int32>& Members, const FRect& MemberBounds, const FRect& Placed
	) const;
	void MergeIslandInto(int32 IslandIndex, int32 Leader, const FVector2D& Delta);
	void PackComponents();
	[[nodiscard]]
	double ComponentBandGap() const;
	void PackAuthoredComponents();
	[[nodiscard]]
	FVector2D AuthoredComponentOffset(
		const FComponentState& Component, const FRect& Bounds, TOptional<double> PreviousBandBottom, double BandGap
	) const;
	[[nodiscard]]
	bool IsUnwiredComponent(const FComponentState& Component) const;
	void PackCellAlignedComponents();
	[[nodiscard]]
	bool FitsOpenUnwiredRow(const FCellPackState& State, const FRect& Bounds, double RowGap) const;
	void PlaceInOpenUnwiredRow(FComponentState& Component, const FRect& Bounds, double RowGap, FCellPackState& State);
	void PlaceNewCellBand(FComponentState& Component, const FRect& Bounds, double BandGap, FCellPackState& State);
	[[nodiscard]]
	double CellBandTop(const FCellPackState& State, double BandGap) const;
	void PackAnchoredComponents();
	void ShiftSubsectionsForDataFlow();
	void ApplyDataFlowShifts(TConstArrayView<FDataFlowRequirement> Requirements, const FShiftSolution& Solved);
	void ReportUnsettledDataFlowShift();
	void ReportDroppedDataFlowConstraint(const FDataFlowRequirement& Dropped);
	[[nodiscard]]
	TArray<FDataFlowRequirement> CollectDataFlowConstraints() const;
	[[nodiscard]]
	TArray<TArray<int32>> BoundEventBinders() const;
	[[nodiscard]]
	static bool HangsUnderBinder(const TArray<TArray<int32>>& Binders, int32 Event, int32 Binder);
	[[nodiscard]]
	FDataFlowRequirement BinderRequirement(const FDataEdgeState& Edge) const;
	[[nodiscard]]
	FDataFlowRequirement ForwardRequirement(const FDataEdgeState& Edge) const;
	void ReportDataFlowShift(int32 ComponentIndex, double Shift, const FDataFlowRequirement& Reason);

	void BuildResult();
	void AddPlannedNodes();
	void AddPlannedColumns();
	[[nodiscard]]
	TOptional<FPlannedColumn> PlannedColumnOf(int32 ComponentIndex, int32 Rank) const;
	void AddExecutionRoutes();
	[[nodiscard]]
	FPlannedEdgeRoute ExecutionRouteOf(const FExecutionEdgeState& Edge) const;
	[[nodiscard]]
	double RealColumnWidth(const FVertexState& Virtual) const;
	void AddDataRoutes();
	void RecordPlanCounts();

	void AddDiagnostic(EDiagnosticSeverity Severity, EDiagnosticCode Code, const FString& Subject, FString Message);
	void BuildPorts(FNodeState& Node, const FNodeSnapshot& SourceNode);
	void AddPortRun(FNodeState& Node, const FNodeSnapshot& SourceNode, const FPortSnapshot& Port, int32 Copies);
	void AcceptPort(FNodeState& Node, const FString& NodeKey, const FPortSnapshot& Port);
	void ClampPortOffset(FPortSnapshot& Port, const FString& NodeKey);
	void AddNodeRun(const FNodeSnapshot& SourceNode, int32 Copies);
	void AcceptNode(const FNodeSnapshot& SourceNode);
	void ClampNodeSize(FNodeSnapshot& Node);
	void DropNonFiniteOriginalPosition(FNodeSnapshot& Node);
	struct FResolvedEndpoint
	{
		int32 Node = INDEX_NONE;
		int32 Port = INDEX_NONE;
	};
	[[nodiscard]]
	TOptional<FResolvedEndpoint> ResolveEndpoint(
		const FPortReference& Reference, EPortDirection Direction, EPortKind Kind, const FString& EdgeKey
	);
	struct FResolvedEdgeEnds
	{
		FResolvedEndpoint Source;
		FResolvedEndpoint Target;
	};
	[[nodiscard]]
	TOptional<FResolvedEdgeEnds> ResolveEdgeEnds(
		const FPortReference& Source, const FPortReference& Target, EPortKind Kind, const FString& EdgeKey
	);
	enum class EEdgeKeyUse : uint8
	{
		Usable,
		Omitted,
	};
	struct FEdgeKeyCheck
	{
		const TCHAR* EmptyKeySubject = nullptr;
		const TCHAR* EmptyKeyMessage = nullptr;
	};
	EEdgeKeyUse CheckEdgeKey(const FEdgeKey& Key, const TMap<FEdgeKey, int32>& EdgeKeyCounts, const FEdgeKeyCheck& Check);
	void AddExecutionEdgeState(const FExecutionEdgeSnapshot& SourceEdge, const FResolvedEdgeEnds& Ends);
	void AddDataEdgeState(const FDataEdgeSnapshot& SourceEdge, const FResolvedEdgeEnds& Ends);
	template<typename TEdgeSnapshot>
	struct TEdgeFamily
	{
		EPortKind Kind = EPortKind::Execution;
		FEdgeKeyCheck KeyCheck;
		void (FLayoutBuilder::*AddState)(const TEdgeSnapshot&, const FResolvedEdgeEnds&) = nullptr;
	};
	template<typename TEdgeSnapshot>
	void BuildEdges(
		const TArray<TEdgeSnapshot>& Edges, const TEdgeFamily<TEdgeSnapshot>& Family, const TMap<FEdgeKey, int32>& EdgeKeyCounts
	);
	void SortIncidentEdges();
	void VisitTarjan(int32 NodeIndex, FTarjanState& State);
	[[nodiscard]]
	TArray<int32> SortedExecutionSuccessors(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsCycleScc(const FSccState& Scc) const;
	void NormalizeSccs(TArray<TArray<int32>> FoundSccs);
	void BuildComponentLayers(FComponentState& Component);
	void ApplyOrderingSweep(FComponentState& Component, ESweepDirection Direction, EOrderingPrimaryMetric PrimaryMetric);
	void SortLayerByNeighbours(TArray<int32>& Layer, ENeighbourSide NeighbourSide, EOrderingPrimaryMetric PrimaryMetric);
	[[nodiscard]]
	FNeighbourMetric MeasureNeighbours(const FVertexState& Vertex, ENeighbourSide NeighbourSide) const;
	[[nodiscard]]
	TArray<double> NeighbourOrderValues(const FVertexState& Vertex, ENeighbourSide NeighbourSide) const;
	[[nodiscard]]
	TOptional<double> NeighbourOrderValue(
		const FVertexState& Vertex, const FSegmentState& Segment, ENeighbourSide NeighbourSide
	) const;
	void ApplyHardOrder(TArray<int32>& Layer);
	[[nodiscard]]
	FLayerOrderGraph BuildLayerOrderGraph(const TArray<int32>& Layer) const;
	void SortByDesiredOrder(TArray<int32>& Values, const TMap<int32, int32>& DesiredOrder) const;
	[[nodiscard]]
	TArray<int32> TopologicalLayerOrder(const TArray<int32>& Layer, FLayerOrderGraph& Graph) const;
	void AppendUnorderedVertices(const TArray<int32>& Layer, const FLayerOrderGraph& Graph, TArray<int32>& Ordered);
	void ReportConflictingLayerOrder(int32 FirstUnordered);
	void ImproveByAdjacentSwaps(FComponentState& Component, ESwapScanOrder ScanOrder, int32& RemainingEvaluationBudget);
	void ImproveLayerByAdjacentSwaps(
		FComponentState& Component, int32 Rank, ESwapScanOrder ScanOrder, int32& RemainingEvaluationBudget
	);
	void TryAdjacentSwap(FComponentState& Component, int32 Rank, int32 Index);
	[[nodiscard]]
	int64 CrossingsAroundRank(const FComponentState& Component, int32 Rank) const;
	void SwapAdjacent(TArray<int32>& Layer, int32 Index);
	[[nodiscard]]
	bool LayerHonorsHardOrder(const TArray<int32>& Layer) const;
	[[nodiscard]]
	int64 CountCrossings(const FComponentState& Component) const;
	[[nodiscard]]
	int64 CountCrossingsBetweenRanks(const FComponentState& Component, int32 LowerRank) const;
	[[nodiscard]]
	TArray<FLayerSegment> CollectCrossingSegments(const FComponentState& Component, int32 LowerRank) const;
	[[nodiscard]]
	bool IsUnchainedSegmentIntoRank(const FSegmentState& Segment, int32 TargetRank) const;
	[[nodiscard]]
	FLayerSegment MakeLayerSegment(const FSegmentState& Segment) const;
	void OrderDataDummies(FComponentState& Component);
	[[nodiscard]]
	TArray<TArray<int32>> DataDummiesByRank(const FComponentState& Component) const;
	[[nodiscard]]
	TArray<int32> ComponentDataChains(int32 ComponentIndex) const;
	[[nodiscard]]
	int32 SpineVertexAt(TConstArrayView<FAlignmentBlock> Blocks, int32 SourceVertex, int32 Rank) const;
	void MarkUpperReaders(TConstArrayView<int32> ComponentChains, TConstArrayView<FAlignmentBlock> Blocks);
	void ChooseDataLaneSides(TConstArrayView<int32> ComponentChains);
	[[nodiscard]]
	FDisjointSets BundleChainsBySharedReader(TConstArrayView<int32> ComponentChains) const;
	[[nodiscard]]
	bool SharesReader(const FDataChainState& A, const FDataChainState& B) const;
	[[nodiscard]]
	FBundleTally TallyBundles(TConstArrayView<int32> ComponentChains, FDisjointSets& Bundles) const;
	[[nodiscard]]
	EDataLaneSide LoneChainSide(const FDataChainState& Chain) const;
	[[nodiscard]]
	FDummyAnchors AnchorDataDummies(
		FComponentState& Component, const TArray<TArray<int32>>& DummiesByRank, TConstArrayView<FAlignmentBlock> Blocks
	);
	[[nodiscard]]
	FRankAnchors SplitRankDummies(TConstArrayView<int32> Dummies, int32 Rank, TConstArrayView<FAlignmentBlock> Blocks) const;
	static void SortRankAnchors(FRankAnchors& Anchors);
	void InsertAnchoredDummies(TArray<int32>& Layer, const FRankAnchors& Anchors, TMap<int32, int32>& LaneLocks);
	void PlaceFreeDataDummies(FComponentState& Component, const FDummyAnchors& Anchors);
	void PlaceDataDummy(FComponentState& Component, int32 Dummy, const TMap<int32, int32>& LaneLocks);
	void RenumberLayer(const TArray<int32>& Layer, int32 FromOrder);
	[[nodiscard]]
	int32 FindDataDummySlot(const FComponentState& Component, int32 Dummy, const TMap<int32, int32>& LaneLocks) const;
	[[nodiscard]]
	double LayerFraction(const FComponentState& Component, const FVertexState& Neighbour) const;
	void ScanIncomingHop(const FComponentState& Component, const FVertexState& Vertex, FDummySlotScan& Scan) const;
	void ScanOutgoingHop(const FComponentState& Component, const FVertexState& Vertex, int32 OutHop, FDummySlotScan& Scan) const;
	[[nodiscard]]
	int32 BestDummySlot(const TArray<int32>& Layer, const FDummySlotScan& Scan, const TMap<int32, int32>& LaneLocks) const;
	void ChooseDataReaders(FComponentState& Component);
	struct FLayerTrial
	{
		TArray<TArray<int32>> Layers;
		bool bReportedBranchOrder = false;
		int32 DiagnosticCount = 0;
	};
	[[nodiscard]]
	TArray<int32> ResetChainPreferencesIn(const FComponentState& Component);
	[[nodiscard]]
	static bool IsReaderOnChainSide(const FDataChainState& Chain, const FDataEdgeState& Edge);
	[[nodiscard]]
	bool IsPreferredEndHop(const FDataChainState& Chain, const FDataEdgeState& Edge, const TArray<FAlignmentBlock>& Blocks) const;
	void CollectEndHopPreferences(TConstArrayView<int32> Chains, const TArray<FAlignmentBlock>& Blocks);
	[[nodiscard]]
	bool AnyChainHasCompetingReaders(TConstArrayView<int32> Chains) const;
	[[nodiscard]]
	FLayerTrial SaveLayerTrial(const FComponentState& Component) const;
	void RestoreLayerTrial(FComponentState& Component, const FLayerTrial& Saved);
	void SortEndHopsByTrialRows(FComponentState& Component, TArray<FAlignmentBlock>& Blocks, TConstArrayView<int32> Chains);
	void SortEndHopsByRowDistance(FDataChainState& Chain) const;
	[[nodiscard]]
	TArray<FAlignmentBlock> SelectAlignmentBlocks(FComponentState& Component, EBlockClaims Claims);
	[[nodiscard]]
	TArray<int32> AlignmentCandidateEdges(const FComponentState& Component) const;
	[[nodiscard]]
	bool AlignmentEdgeLess(int32 A, int32 B) const;
	[[nodiscard]]
	int32 AlignmentPreference(const FExecutionEdgeState& Edge) const;
	void ClaimExecutionChains(TConstArrayView<int32> CandidateEdges, FSegmentClaims& Claims) const;
	[[nodiscard]]
	bool IsChainFree(const FExecutionEdgeState& Edge, const FSegmentClaims& Claims) const;
	void ClaimChain(int32 EdgeIndex, FSegmentClaims& Claims) const;
	void ClaimColumnEdgeHops(TConstArrayView<int32> CandidateEdges, FSegmentClaims& Claims) const;
	void ClaimDataHops(const FComponentState& Component, EBlockClaims BlockClaims, FSegmentClaims& Claims) const;
	[[nodiscard]]
	EHopClaim ClaimDataHop(int32 SegmentIndex, FSegmentClaims& Claims) const;
	[[nodiscard]]
	TArray<FAlignmentBlock> ChainAlignmentBlocks(const FComponentState& Component, const FSegmentClaims& Claims);
	void ScoreAlignmentBlocks(const FComponentState& Component, TArray<FAlignmentBlock>& Blocks);
	[[nodiscard]]
	TArray<int32> FindCyclicAlignmentBlocks(const FComponentState& Component, const TArray<FAlignmentBlock>& Blocks) const;
	void SplitCyclicDataBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks, EBlockClaims Claims);
	struct FComponentDataHops
	{
		TArray<int32> EndHops;
		TArray<int32> LaneHops;
	};
	[[nodiscard]]
	FComponentDataHops CollectComponentDataHops(const FComponentState& Component) const;
	void ReleaseHops(TConstArrayView<int32> Hops);
	void ReleaseHopsUntilAcyclic(
		FComponentState& Component, TArray<FAlignmentBlock>& Blocks, EBlockClaims Claims, const FComponentDataHops& Hops
	);
	[[nodiscard]]
	TArray<int32> HopsInsideCyclicBlocks(TConstArrayView<int32> Cyclic, const FComponentDataHops& Hops) const;
	[[nodiscard]]
	TArray<int32> UnreleasedHopsInsideBlock(TConstArrayView<int32> Hops, int32 BlockIndex) const;
	[[nodiscard]]
	bool IsUnreleasedHopInsideBlock(int32 SegmentIndex, int32 BlockIndex) const;
	void OrderAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks);
	[[nodiscard]]
	FBlockOrderGraph ChooseBlockOrderGraph(const FComponentState& Component, int32 BlockCount) const;
	[[nodiscard]]
	FBlockOrderGraph BuildBlockOrderGraph(
		const FComponentState& Component, int32 BlockCount, ELayerOrderConstraints LayerOrderConstraints
	) const;
	void ReportContradictoryBranchOrder(const FAlignmentBlock& FirstUnordered);
	void SortLayersByBlockOrder(FComponentState& Component, const TArray<FAlignmentBlock>& Blocks);
	void PositionAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks);
	void PositionAlignmentBlock(const FBlockStacking& Stacking, int32 BlockIndex);
	[[nodiscard]]
	double AuthoredBlockBase(const FComponentState& Component, const FAlignmentBlock& Block) const;
	void RaiseFloorForVertex(const FBlockStacking& Stacking, int32 VertexIndex, FBlockFloor& Floor) const;
	[[nodiscard]]
	double FloorBelowNeighbour(const FBlockStacking& Stacking, int32 VertexIndex, int32 PreviousVertex) const;
	void RaiseFloorForBranchConstraints(const FBlockStacking& Stacking, int32 VertexIndex, FBlockFloor& Floor) const;
	[[nodiscard]]
	double FloorBelowBranch(const FBlockStacking& Stacking, int32 VertexIndex, int32 BeforeVertex) const;
	[[nodiscard]]
	double SnapBlockBase(const FAlignmentBlock& Block, double BaseY, double LaneRowSpacing) const;
	void PlaceBlockVertices(const FAlignmentBlock& Block);
	void PositionRankColumns(FComponentState& Component);
	struct FCorridorWalk
	{
		TSet<int32> Visiting;
		TMap<int32, double> Cache;
	};
	[[nodiscard]]
	double MeasurePureInputCorridor(int32 NodeIndex, FCorridorWalk& Walk, bool& bHitCycle) const;
	void PlacePureWave(FComponentState& Component, TArray<int32>& RemainingPureNodes);
	[[nodiscard]]
	TOptional<FPureWaveCandidate> PureWaveCandidate(int32 NodeIndex) const;
	[[nodiscard]]
	FPureWaveCandidate PlacedReadersOf(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsPreferredPrimaryTarget(const FPureWaveCandidate& Candidate, int32 Target, int32 PortOrder) const;
	[[nodiscard]]
	EProviderSide PureProviderSide(const FNodeState& Provider, const FNodeState& PrimaryTarget, int32 TargetPortOrder) const;
	[[nodiscard]]
	bool UsesAuthoredPositions(const FNodeState& A, const FNodeState& B) const;
	[[nodiscard]]
	bool PureWaveCandidateLess(const FPureWaveCandidate& A, const FPureWaveCandidate& B) const;
	[[nodiscard]]
	bool PrimaryTargetLess(int32 A, int32 B) const;
	[[nodiscard]]
	FProviderTieKey ProviderTieKeyOf(int32 NodeIndex) const;
	[[nodiscard]]
	TMap<int64, double> ProviderColumnWidths(const TArray<FPureWaveCandidate>& Candidates) const;
	[[nodiscard]]
	double PureVerticalClearance() const;
	[[nodiscard]]
	TArray<FRect> PlacedNodeObstacles(const FComponentState& Component) const;
	void PlaceDataOnlyAnchors(FComponentState& Component, TArray<int32>& RemainingPureNodes);
	struct FAnchorStack
	{
		TArray<FRect> Obstacles;
		double VerticalClearance = 0.0;
		double DesiredY = 0.0;
	};
	[[nodiscard]]
	bool HasRemainingDataTarget(int32 NodeIndex, const TArray<int32>& RemainingPureNodes) const;
	[[nodiscard]]
	TArray<int32> DataOnlySinks(const TArray<int32>& RemainingPureNodes);
	[[nodiscard]]
	FRect AnchorFootprint(const FNodeState& Node) const;
	void PlaceDataOnlySinks(const FComponentState& Component, TConstArrayView<int32> Sinks);
	void PlaceDataOnlySink(const FComponentState& Component, FNodeState& Node, FAnchorStack& Stack);
	void AddDataLaneObstacles(const FComponentState& Component, TArray<FRect>& Obstacles) const;
	void PlacePureNode(const FPureWaveCandidate& Candidate, double ProviderColumnWidth, TArray<FRect>& Obstacles);
	[[nodiscard]]
	double ProviderX(const FNodeState& Node, const FPureWaveCandidate& Candidate, double ProviderColumnWidth) const;
	[[nodiscard]]
	double UnsnappedProviderX(const FNodeState& Node, const FPureWaveCandidate& Candidate, double ProviderColumnWidth) const;
	[[nodiscard]]
	TOptional<double> ReaderAlignedProviderX(const FNodeState& Node, const TArray<int32>& PlacedTargets) const;
	[[nodiscard]]
	TOptional<double> RightOfPlacedExecutionSources(const FNodeState& Node) const;
	[[nodiscard]]
	double ProviderDesiredY(const FNodeState& Node, const FPureWaveCandidate& Candidate) const;
	[[nodiscard]]
	TArray<double> ReaderPinAlignedYs(const FNodeState& Node, const TArray<int32>& PlacedTargets) const;
	[[nodiscard]]
	double FindCollisionFreeY(const FNodeState& Node, double X, double DesiredY, const TArray<FRect>& Obstacles) const;
	[[nodiscard]]
	double FindCollisionFreeY(const FVector2D& Size, double X, double DesiredY, const TArray<FRect>& Obstacles) const;
	[[nodiscard]]
	double FindCollisionFreeProviderY(
		const FNodeState& Node, double X, double DesiredY, EProviderSide ProviderSide, const TArray<FRect>& Obstacles
	) const;
	[[nodiscard]]
	TOptional<double> PlacementSnapGrid() const;
	[[nodiscard]]
	FVector2D LayoutStackNaturally(int32 NodeIndex);
	[[nodiscard]]
	bool FeedsSelfTarget(int32 Source, int32 Target) const;
	[[nodiscard]]
	bool StacksAbove(int32 NodeIndex) const;
	[[nodiscard]]
	FVector2D PackStackChildren(int32 NodeIndex, double RowWidth);
	void PlaceStackChildren(int32 NodeIndex);
	[[nodiscard]]
	bool UsesInputStacks() const;
	[[nodiscard]]
	bool UsesDataVirtualChains() const;
	[[nodiscard]]
	double StackMicrogrid() const;
	[[nodiscard]]
	TArray<int32> ForwardExecutionChildren(int32 NodeIndex) const;
	void OrderChildrenByMajoritySide(int32 NodeIndex, int32 SpineChild, TArray<int32>& Children) const;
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
	double ColumnSnapGrid() const;
	[[nodiscard]]
	bool IsHybridGrid() const;
	[[nodiscard]]
	bool IsPreserveMode() const;
	[[nodiscard]]
	bool IsDocumentRuleEnabled(EDocumentRule Rule) const;
	[[nodiscard]]
	bool UsesDocumentRule(EDocumentRule Rule) const;
	[[nodiscard]]
	bool UsesBranchSlices() const;
	[[nodiscard]]
	bool AuthoredNodeLess(int32 A, int32 B) const;
	[[nodiscard]]
	bool AuthoredVertexLess(int32 A, int32 B) const;
	[[nodiscard]]
	bool ReadingNodeLess(int32 A, int32 B) const;
	[[nodiscard]]
	bool RootLess(int32 A, int32 B) const;
	void ResolveComponentRoots(FComponentState& Component);
	[[nodiscard]]
	TArray<int32> CollectExecutionRoots(const FComponentState& Component) const;
	[[nodiscard]]
	bool HasLinkedExecutionInputInComponent(int32 NodeIndex) const;
	[[nodiscard]]
	TMap<int32, int32> RootJoinEntryOrder(const TArray<int32>& Roots) const;
	[[nodiscard]]
	TMap<int32, int32> ReachableEntryPorts(int32 Root) const;
	void VisitEntryEdges(int32 NodeIndex, FEntryPortSearch& Search) const;
	[[nodiscard]]
	bool ComponentRootLess(int32 A, int32 B, const TMap<int32, int32>& JoinEntryOrder) const;
	void AssignComponentAnchor(FComponentState& Component) const;
	[[nodiscard]]
	int32 FirstExecutionNodeOrFirstNode(const FComponentState& Component) const;
	[[nodiscard]]
	bool HasExecutionParticipant(const FComponentState& Component) const;
	[[nodiscard]]
	bool ComponentReadingLess(const FComponentState& Left, const FComponentState& Right) const;
	[[nodiscard]]
	TArray<int32> OrderComponentsForReading() const;
	[[nodiscard]]
	TArray<int32> ReadingOrderBeforeComments() const;
	[[nodiscard]]
	TArray<int32> KeepCommentBandsTogether(const TArray<int32>& Order) const;
	[[nodiscard]]
	bool IsDetachedComponent(const FComponentState& Component) const;
	[[nodiscard]]
	TArray<int32> CommentGroupComponents(const FCommentGroupSnapshot& Group, const FCommentBands& Bands) const;
	void JoinCommentGroup(const FCommentGroupSnapshot& Group, FCommentBands& Bands) const;
	[[nodiscard]]
	TArray<int32> OrderReadersAfterProviders(TConstArrayView<int32> Order) const;
	[[nodiscard]]
	TArray<int32> OrderBoundEventsAfterBinder(TConstArrayView<int32> Order) const;
	[[nodiscard]]
	FComponentDataLinks CollectSameBandDataLinks() const;
	[[nodiscard]]
	bool IsSameBandCrossComponentEdge(const FDataEdgeState& Edge) const;
	[[nodiscard]]
	int32 OrderBand(int32 ComponentIndex) const;
	[[nodiscard]]
	TArray<int32> EarliestBinders(const TArray<int32>& Ranks) const;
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
	TArray<FOrderConstraint> JoinLaneConstraints;
	TSet<int32> JoinLaneHeads;
	TArray<FDataChainState> DataChains;
	TSet<int32> ReleasedDataHops;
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
	Settings.BranchPathGapCells = FMath::Clamp(Settings.BranchPathGapCells, 0, 64);
	Settings.EventGroupMinGapCells = FMath::Clamp(Settings.EventGroupMinGapCells, 0, 64);
	Settings.CommentPadding = FMath::Clamp(Settings.CommentPadding, 0.0, 4096.0);
	Settings.DataLaneRowSpacing = NonNegativeFinite(Settings.DataLaneRowSpacing);
}

bool FLayoutBuilder::IsGridEnabled() const { return Settings.GridPolicy != EGridPolicy::None; }

double FLayoutBuilder::ColumnSnapGrid() const { return IsGridEnabled() ? LayoutCell() : 0.0; }

bool FLayoutBuilder::IsHybridGrid() const { return Settings.GridPolicy == EGridPolicy::HybridExecution; }

bool FLayoutBuilder::IsPreserveMode() const
{ return Settings.LayoutMode == ELayoutMode::PreserveAuthored && bHasAuthoredLayout; }

bool FLayoutBuilder::IsDocumentRuleEnabled(const EDocumentRule Rule) const
{
	switch (Rule)
	{
		case EDocumentRule::BranchSlices:
			return Settings.BranchPathGapCells > 0;
		case EDocumentRule::StackInputsFromConsumerTop:
			return Settings.bStackInputsBelowReader;
		case EDocumentRule::DataVirtualChains:
			return Settings.bDataVirtualChains;
		case EDocumentRule::OrderSubsectionsByLifecycle:
			return Settings.bOrderSubsectionsByLifecycle;
		case EDocumentRule::RankLoopBodies:
			return Settings.bRankLoopBodies;
		case EDocumentRule::ColumnEdgeRouteWaypoints:
			return Settings.bColumnEdgeRouteWaypoints;
		case EDocumentRule::SharedInputsAtFork:
			return Settings.bSharedInputsAtFork;
		case EDocumentRule::UnwiredNodesShareRow:
			return Settings.bUnwiredNodesShareRow;
		case EDocumentRule::ShiftSubsectionsForDataFlow:
			return Settings.bEventGroupDataFlowShiftsRight;
	}
	return false;
}

bool FLayoutBuilder::UsesDocumentRule(const EDocumentRule Rule) const
{ return IsDocumentRuleEnabled(Rule) && !IsPreserveMode(); }

bool FLayoutBuilder::UsesBranchSlices() const { return UsesDocumentRule(EDocumentRule::BranchSlices); }

bool FLayoutBuilder::UsesInputStacks() const { return UsesDocumentRule(EDocumentRule::StackInputsFromConsumerTop); }

bool FLayoutBuilder::UsesDataVirtualChains() const { return UsesDocumentRule(EDocumentRule::DataVirtualChains); }

double FLayoutBuilder::StackMicrogrid() const { return FMath::Max(1.0, Settings.GridSize.X); }

double FLayoutBuilder::LayoutCell() const { return Settings.LayoutCellSize; }

double FLayoutBuilder::GridX() const { return IsGridEnabled() ? Settings.GridSize.X : 0.0; }

double FLayoutBuilder::GridY() const { return IsGridEnabled() ? Settings.GridSize.Y : 0.0; }

bool FLayoutBuilder::AuthoredNodeLess(const int32 A, const int32 B) const
{
	return AuthoredPlacementLess(
		Nodes[A].Snapshot, Nodes[B].Snapshot, [](const FNodeSnapshot& Node) -> const FString& { return Node.Key.Value; }
	);
}

bool FLayoutBuilder::AuthoredVertexLess(const int32 A, const int32 B) const
{
	return AuthoredPlacementLess(
		Vertices[A], Vertices[B], [](const FVertexState& Vertex) -> const FString& { return Vertex.StableKey; }
	);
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
	if (UsesDocumentRule(EDocumentRule::OrderSubsectionsByLifecycle) && Left.SubsectionPriority != Right.SubsectionPriority)
	{
		return Left.SubsectionPriority < Right.SubsectionPriority;
	}
	if (IsPreserveMode() || Settings.bAuthoredRootOrder) { return AuthoredNodeLess(A, B); }
	const int32 NameOrder = Left.EntryName.Compare(Right.EntryName, ESearchCase::IgnoreCase);
	if (NameOrder != 0) { return NameOrder < 0; }
	return StableLess(Left.Key.Value, Right.Key.Value);
}

[[nodiscard]]
TMap<int32, TSet<int32>> EntryPortsByNode(const TArray<TMap<int32, int32>>& EntryPortsPerRoot)
{
	TMap<int32, TSet<int32>> PortsByNode;
	for (const TMap<int32, int32>& EntryPorts : EntryPortsPerRoot)
	{
		for (const TPair<int32, int32>& Port : EntryPorts)
		{
			PortsByNode.FindOrAdd(Port.Key).Add(Port.Value);
		}
	}
	return PortsByNode;
}

[[nodiscard]]
int32 LowestJoinEntryPort(const TMap<int32, int32>& EntryPorts, const TMap<int32, TSet<int32>>& PortsByNode)
{
	int32 Order = MAX_int32;
	for (const TPair<int32, int32>& Port : EntryPorts)
	{
		const bool bEnteredThroughSeveralPorts = PortsByNode.FindChecked(Port.Key).Num() > 1;
		if (bEnteredThroughSeveralPorts) { Order = FMath::Min(Order, Port.Value); }
	}
	return Order;
}

void FLayoutBuilder::ResolveComponentRoots(FComponentState& Component)
{
	TArray<int32> Roots = CollectExecutionRoots(Component);
	const bool bOrderByJoinEntry = !IsPreserveMode() && Roots.Num() > 1;
	const TMap<int32, int32> JoinEntryOrder = bOrderByJoinEntry ? RootJoinEntryOrder(Roots) : TMap<int32, int32>();
	Roots.Sort([this, &JoinEntryOrder](const int32 A, const int32 B) { return ComponentRootLess(A, B, JoinEntryOrder); });
	Component.Roots = Roots;
	AssignComponentAnchor(Component);
}

TArray<int32> FLayoutBuilder::CollectExecutionRoots(const FComponentState& Component) const
{
	TArray<int32> Roots;
	for (const int32 NodeIndex : Component.Nodes)
	{
		const bool bExecutionRoot = IsExecutionParticipant(Nodes[NodeIndex])
								 && !HasLinkedExecutionInputInComponent(NodeIndex);
		if (bExecutionRoot) { Roots.Add(NodeIndex); }
	}
	return Roots;
}

bool FLayoutBuilder::HasLinkedExecutionInputInComponent(const int32 NodeIndex) const
{
	const FNodeState& Node = Nodes[NodeIndex];
	return Node.ExecutionIn.ContainsByPredicate(
		[this, &Node](const int32 EdgeIndex)
		{ return Nodes[ExecutionEdges[EdgeIndex].SourceNode].Component == Node.Component; }
	);
}

TMap<int32, int32> FLayoutBuilder::RootJoinEntryOrder(const TArray<int32>& Roots) const
{
	TArray<TMap<int32, int32>> EntryPortsPerRoot;
	EntryPortsPerRoot.Reserve(Roots.Num());
	for (const int32 Root : Roots)
	{
		EntryPortsPerRoot.Add(ReachableEntryPorts(Root));
	}
	const TMap<int32, TSet<int32>> PortsByNode = EntryPortsByNode(EntryPortsPerRoot);
	TMap<int32, int32> JoinEntryOrder;
	for (int32 RootIndex = 0; RootIndex < Roots.Num(); ++RootIndex)
	{
		JoinEntryOrder.Add(Roots[RootIndex], LowestJoinEntryPort(EntryPortsPerRoot[RootIndex], PortsByNode));
	}
	return JoinEntryOrder;
}

TMap<int32, int32> FLayoutBuilder::ReachableEntryPorts(const int32 Root) const
{
	FEntryPortSearch Search;
	Search.Queue.Add(Root);
	Search.Reached.Add(Root);
	for (int32 Head = 0; Head < Search.Queue.Num(); ++Head)
	{
		VisitEntryEdges(Search.Queue[Head], Search);
	}
	return MoveTemp(Search.LowestPortByNode);
}

void FLayoutBuilder::VisitEntryEdges(const int32 NodeIndex, FEntryPortSearch& Search) const
{
	for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
	{
		const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		if (Nodes[Edge.TargetNode].Component != Nodes[NodeIndex].Component) { continue; }
		int32& Lowest = Search.LowestPortByNode.FindOrAdd(Edge.TargetNode, MAX_int32);
		Lowest = FMath::Min(Lowest, GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.SemanticOrder);
		if (Search.Reached.Contains(Edge.TargetNode)) { continue; }
		Search.Reached.Add(Edge.TargetNode);
		Search.Queue.Add(Edge.TargetNode);
	}
}

bool FLayoutBuilder::ComponentRootLess(const int32 A, const int32 B, const TMap<int32, int32>& JoinEntryOrder) const
{
	const FNodeSnapshot& Left = Nodes[A].Snapshot;
	const FNodeSnapshot& Right = Nodes[B].Snapshot;
	if (UsesDocumentRule(EDocumentRule::OrderSubsectionsByLifecycle) && Left.SubsectionPriority != Right.SubsectionPriority)
	{
		return Left.SubsectionPriority < Right.SubsectionPriority;
	}
	const int32 LeftJoin = JoinEntryOrder.FindRef(A);
	const int32 RightJoin = JoinEntryOrder.FindRef(B);
	if (LeftJoin != RightJoin) { return LeftJoin < RightJoin; }
	return RootLess(A, B);
}

void FLayoutBuilder::AssignComponentAnchor(FComponentState& Component) const
{
	if (Component.Roots.IsEmpty())
	{
		Component.AnchorNode = FirstExecutionNodeOrFirstNode(Component);
		return;
	}
	Component.AnchorNode = Component.Roots[0];
	Component.LifecyclePriority = Nodes[Component.Roots[0]].Snapshot.SubsectionPriority;
}

int32 FLayoutBuilder::FirstExecutionNodeOrFirstNode(const FComponentState& Component) const
{
	const int32* Found = Component.Nodes.FindByPredicate([this](const int32 NodeIndex)
														 { return IsExecutionParticipant(Nodes[NodeIndex]); });
	return Found != nullptr ? *Found : Component.Nodes[0];
}

bool FLayoutBuilder::HasExecutionParticipant(const FComponentState& Component) const
{
	return Component.Nodes.ContainsByPredicate([this](const int32 NodeIndex)
											   { return IsExecutionParticipant(Nodes[NodeIndex]); });
}

bool FLayoutBuilder::ComponentReadingLess(const FComponentState& Left, const FComponentState& Right) const
{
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
	const TArray<int32> Order = ReadingOrderBeforeComments();
	if (IsPreserveMode() || Snapshot.CommentGroups.IsEmpty()) { return Order; }
	return KeepCommentBandsTogether(Order);
}

TArray<int32> FLayoutBuilder::ReadingOrderBeforeComments() const
{
	TArray<int32> Order;
	for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
	{
		Order.Add(ComponentIndex);
	}
	Order.Sort([this](const int32 A, const int32 B) { return ComponentReadingLess(Components[A], Components[B]); });
	if (!IsPreserveMode() && Settings.OrderGroupsByDataFlow != EOrderGroupsByDataFlow::Off)
	{
		Order = OrderReadersAfterProviders(Order);
	}
	if (!IsPreserveMode() && Settings.bBoundEventsFollowBinder) { Order = OrderBoundEventsAfterBinder(Order); }
	return Order;
}

TArray<int32> FLayoutBuilder::KeepCommentBandsTogether(const TArray<int32>& Order) const
{
	FCommentBands Bands(Order, Components.Num());
	for (const FCommentGroupSnapshot& Group : Snapshot.CommentGroups)
	{
		JoinCommentGroup(Group, Bands);
	}
	return Bands.Emit(Order);
}

bool FLayoutBuilder::IsDetachedComponent(const FComponentState& Component) const
{
	if (Component.Roots.IsEmpty()) { return false; }
	return Algo::AllOf(Component.Roots, [this](const int32 Root) { return HasExecutionInput(Root); });
}

TArray<int32> FLayoutBuilder::CommentGroupComponents(const FCommentGroupSnapshot& Group, const FCommentBands& Bands) const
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
	return Bands.SortedByPosition(MoveTemp(Grouped));
}

void FLayoutBuilder::JoinCommentGroup(const FCommentGroupSnapshot& Group, FCommentBands& Bands) const
{
	int32 FirstExecution = INDEX_NONE;
	TMap<int32, int32> FirstInBand;
	TArray<int32> DataOnly;
	for (const int32 ComponentIndex : CommentGroupComponents(Group, Bands))
	{
		const FComponentState& Component = Components[ComponentIndex];
		if (!HasExecutionParticipant(Component) || IsDetachedComponent(Component))
		{
			DataOnly.Add(ComponentIndex);
			continue;
		}
		if (FirstExecution == INDEX_NONE) { FirstExecution = ComponentIndex; }
		const int32 Band = Settings.bOrderSubsectionsByLifecycle ? Component.LifecyclePriority : 0;
		if (const int32* First = FirstInBand.Find(Band)) { Bands.Join(*First, ComponentIndex); }
		else
		{
			FirstInBand.Add(Band, ComponentIndex);
		}
	}
	if (FirstExecution == INDEX_NONE) { return; }
	for (const int32 ComponentIndex : DataOnly)
	{
		Bands.JoinDataOnly(FirstExecution, ComponentIndex);
	}
}

namespace
{
[[nodiscard]]
FComponentLinks EmptyLinks(const int32 Count)
{
	FComponentLinks Links;
	Links.SetNum(Count);
	return Links;
}

[[nodiscard]]
TArray<int32> RanksInOrder(const TConstArrayView<int32> Order, const int32 Count)
{
	TArray<int32> Ranks;
	Ranks.Init(MAX_int32, Count);
	for (int32 Rank = 0; Rank < Order.Num(); ++Rank)
	{
		Ranks[Order[Rank]] = Rank;
	}
	return Ranks;
}

void SortLinksByRank(FComponentLinks& Links, const TArray<int32>& Ranks)
{
	for (TArray<int32>& Linked : Links)
	{
		Linked.Sort([&Ranks](const int32 A, const int32 B) { return Ranks[A] < Ranks[B]; });
	}
}

class FLinkedComponentEmitter
{
public:
	FLinkedComponentEmitter(const FComponentLinks& InBefore, const FComponentLinks& InAfter, const int32 Count)
		: Before(InBefore)
		, After(InAfter)
		, Visited(false, Count)
	{ Reordered.Reserve(Count); }

	void Emit(const int32 ComponentIndex)
	{
		if (Visited[ComponentIndex]) { return; }
		Visited[ComponentIndex] = true;
		for (const int32 Linked : Before[ComponentIndex])
		{
			Emit(Linked);
		}
		Reordered.Add(ComponentIndex);
		for (const int32 Linked : After[ComponentIndex])
		{
			Emit(Linked);
		}
	}

	[[nodiscard]]
	TArray<int32> TakeOrder()
	{ return MoveTemp(Reordered); }

private:
	const FComponentLinks& Before;
	const FComponentLinks& After;
	TBitArray<> Visited;
	TArray<int32> Reordered;
};

enum class EComponentReady : uint8
{
	Ready,
	Waiting,
};

class FProviderFirstOrder
{
public:
	FProviderFirstOrder(const FComponentLinks& InProviders, const int32 Count)
		: Providers(InProviders)
		, ProviderReaches(GroupReachability(InProviders))
		, Placed(false, Count)
	{
	}

	[[nodiscard]]
	TArray<int32> Repair(TArray<int32> Pending)
	{
		const auto IsReady = [this](const int32 Component) { return Readiness(Component) == EComponentReady::Ready; };
		TArray<int32> Repaired;
		Repaired.Reserve(Pending.Num());
		while (!Pending.IsEmpty())
		{
			const int32 ReadyAt = Pending.IndexOfByPredicate(IsReady);
			const int32 Pick = ReadyAt == INDEX_NONE ? 0 : ReadyAt;
			Placed[Pending[Pick]] = true;
			Repaired.Add(Pending[Pick]);
			Pending.RemoveAt(Pick);
		}
		return Repaired;
	}

private:
	[[nodiscard]]
	EComponentReady Readiness(const int32 Component) const
	{
		for (const int32 Provider : Providers[Component])
		{
			const bool bOnCycle = ProviderReaches[Provider][Component];
			if (!bOnCycle && !Placed[Provider]) { return EComponentReady::Waiting; }
		}
		return EComponentReady::Ready;
	}

	const FComponentLinks& Providers;
	const TArray<TBitArray<>> ProviderReaches;
	TBitArray<> Placed;
};

[[nodiscard]]
FComponentLinks GroupByBinder(const TConstArrayView<int32> Order, const TArray<int32>& Binder)
{
	FComponentLinks Bound = EmptyLinks(Binder.Num());
	for (const int32 ComponentIndex : Order)
	{
		if (Binder[ComponentIndex] != INDEX_NONE) { Bound[Binder[ComponentIndex]].Add(ComponentIndex); }
	}
	return Bound;
}
} // namespace

TArray<int32> FLayoutBuilder::OrderReadersAfterProviders(const TConstArrayView<int32> Order) const
{
	const int32 Count = Components.Num();
	FComponentDataLinks Links = CollectSameBandDataLinks();
	const TArray<int32> Ranks = RanksInOrder(Order, Count);
	SortLinksByRank(Links.Providers, Ranks);
	if (Settings.OrderGroupsByDataFlow == EOrderGroupsByDataFlow::ReadersFollowProvider)
	{
		SortLinksByRank(Links.Readers, Ranks);
	}
	else
	{
		Links.Readers = EmptyLinks(Count);
	}
	FLinkedComponentEmitter Emitter(Links.Providers, Links.Readers, Count);
	for (const int32 ComponentIndex : Order)
	{
		Emitter.Emit(ComponentIndex);
	}
	return FProviderFirstOrder(Links.Providers, Count).Repair(Emitter.TakeOrder());
}

FComponentDataLinks FLayoutBuilder::CollectSameBandDataLinks() const
{
	FComponentDataLinks Links{ EmptyLinks(Components.Num()), EmptyLinks(Components.Num()) };
	for (const FDataEdgeState& Edge : DataEdges)
	{
		if (!IsSameBandCrossComponentEdge(Edge)) { continue; }
		const int32 SourceComponent = Nodes[Edge.SourceNode].Component;
		const int32 TargetComponent = Nodes[Edge.TargetNode].Component;
		Links.Providers[TargetComponent].AddUnique(SourceComponent);
		Links.Readers[SourceComponent].AddUnique(TargetComponent);
	}
	return Links;
}

bool FLayoutBuilder::IsSameBandCrossComponentEdge(const FDataEdgeState& Edge) const
{
	const FNodeState& Source = Nodes[Edge.SourceNode];
	const FNodeState& Target = Nodes[Edge.TargetNode];
	return IsExecutionParticipant(Source) && IsExecutionParticipant(Target) && Components.IsValidIndex(Source.Component)
		&& Components.IsValidIndex(Target.Component) && Source.Component != Target.Component
		&& OrderBand(Source.Component) == OrderBand(Target.Component);
}

int32 FLayoutBuilder::OrderBand(const int32 ComponentIndex) const
{ return Settings.bOrderSubsectionsByLifecycle ? Components[ComponentIndex].LifecyclePriority : 0; }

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
	const TArray<int32> Binder = EarliestBinders(RanksInOrder(Order, Count));
	const FComponentLinks Bound = GroupByBinder(Order, Binder);
	const FComponentLinks NoLinks = EmptyLinks(Count);
	FLinkedComponentEmitter Emitter(NoLinks, Bound, Count);
	for (const int32 ComponentIndex : Order)
	{
		if (Binder[ComponentIndex] == INDEX_NONE) { Emitter.Emit(ComponentIndex); }
	}
	for (const int32 ComponentIndex : Order)
	{
		Emitter.Emit(ComponentIndex);
	}
	return Emitter.TakeOrder();
}

TArray<int32> FLayoutBuilder::EarliestBinders(const TArray<int32>& Ranks) const
{
	const TArray<TArray<int32>> Binders = BoundEventBinders();
	TArray<int32> Earliest;
	Earliest.Init(INDEX_NONE, Binders.Num());
	for (int32 Event = 0; Event < Binders.Num(); ++Event)
	{
		for (const int32 Candidate : Binders[Event])
		{
			int32& Current = Earliest[Event];
			if (Current == INDEX_NONE || Ranks[Candidate] < Ranks[Current]) { Current = Candidate; }
		}
	}
	return Earliest;
}

void FLayoutBuilder::AttachProvidersToEarliestReader(const TConstArrayView<int32> NodeOrder)
{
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

template<typename FItem>
[[nodiscard]]
TArray<int32> IndicesByStableKey(const TArray<FItem>& Items)
{
	TArray<int32> Indices;
	Indices.Reserve(Items.Num());
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		Indices.Add(Index);
	}
	Indices.Sort(
		[&Items](const int32 A, const int32 B)
		{
			const FString& Left = Items[A].Key.Value;
			const FString& Right = Items[B].Key.Value;
			return StableEqual(Left, Right) ? A < B : StableLess(Left, Right);
		}
	);
	return Indices;
}

template<typename FItem, typename FVisitRun>
void ForEachStableKeyRun(const TArray<FItem>& Items, FVisitRun&& VisitRun)
{
	const TArray<int32> Indices = IndicesByStableKey(Items);
	for (int32 Cursor = 0; Cursor < Indices.Num();)
	{
		const FItem& First = Items[Indices[Cursor]];
		int32 End = Cursor + 1;
		while (End < Indices.Num() && StableEqual(First.Key.Value, Items[Indices[End]].Key.Value))
		{
			++End;
		}
		VisitRun(First, End - Cursor);
		Cursor = End;
	}
}

void FLayoutBuilder::BuildPorts(FNodeState& Node, const FNodeSnapshot& SourceNode)
{
	ForEachStableKeyRun(
		SourceNode.Ports,
		[this, &Node, &SourceNode](const FPortSnapshot& Port, const int32 Copies)
		{ AddPortRun(Node, SourceNode, Port, Copies); }
	);
}

void FLayoutBuilder::AddPortRun(FNodeState& Node, const FNodeSnapshot& SourceNode, const FPortSnapshot& Port, const int32 Copies)
{
	if (!Port.Key.IsValid())
	{
		AddDiagnostic(
			EDiagnosticSeverity::Error,
			EDiagnosticCode::EmptyStableKey,
			SourceNode.Key.Value,
			TEXT("A port has an empty stable key and was omitted.")
		);
		return;
	}
	if (Copies > 1)
	{
		AddDiagnostic(
			EDiagnosticSeverity::Error,
			EDiagnosticCode::DuplicateStableKey,
			Port.Key.Value,
			FString::Printf(
				TEXT("Node '%s' contains duplicate port keys; all duplicates were omitted."), *SourceNode.Key.Value
			)
		);
		return;
	}
	AcceptPort(Node, SourceNode.Key.Value, Port);
}

void FLayoutBuilder::AcceptPort(FNodeState& Node, const FString& NodeKey, const FPortSnapshot& Port)
{
	FPortSnapshot AcceptedPort = Port;
	ClampPortOffset(AcceptedPort, NodeKey);
	const int32 PortIndex = Node.Ports.Add(FPortState{ MoveTemp(AcceptedPort) });
	Node.PortByKey.Add(Port.Key, PortIndex);
}

void FLayoutBuilder::ClampPortOffset(FPortSnapshot& Port, const FString& NodeKey)
{
	const bool bInvalidX = !FMath::IsFinite(Port.Offset.X);
	const bool bInvalidY = !FMath::IsFinite(Port.Offset.Y);
	if (!bInvalidX && !bInvalidY) { return; }
	Port.Offset.X = bInvalidX ? 0.0 : Port.Offset.X;
	Port.Offset.Y = bInvalidY ? 0.0 : Port.Offset.Y;
	AddDiagnostic(
		EDiagnosticSeverity::Warning,
		EDiagnosticCode::InvalidNodeGeometry,
		Port.Key.Value,
		FString::Printf(
			TEXT("Port '%s/%s' has a non-finite offset; invalid axes were clamped to zero."), *NodeKey, *Port.Key.Value
		)
	);
}

void FLayoutBuilder::BuildNodes()
{
	ForEachStableKeyRun(
		Snapshot.Nodes, [this](const FNodeSnapshot& SourceNode, const int32 Copies) { AddNodeRun(SourceNode, Copies); }
	);
}

void FLayoutBuilder::AddNodeRun(const FNodeSnapshot& SourceNode, const int32 Copies)
{
	if (!SourceNode.Key.IsValid())
	{
		AddDiagnostic(
			EDiagnosticSeverity::Error,
			EDiagnosticCode::EmptyStableKey,
			TEXT("<node>"),
			TEXT("A node has an empty stable key and was omitted.")
		);
		return;
	}
	if (Copies > 1)
	{
		AddDiagnostic(
			EDiagnosticSeverity::Error,
			EDiagnosticCode::DuplicateStableKey,
			SourceNode.Key.Value,
			TEXT("Duplicate node keys are ambiguous; all nodes with this key were omitted.")
		);
		return;
	}
	AcceptNode(SourceNode);
}

void FLayoutBuilder::AcceptNode(const FNodeSnapshot& SourceNode)
{
	FNodeState Node;
	Node.Snapshot = SourceNode;
	Node.Snapshot.Ports.Reset();
	ClampNodeSize(Node.Snapshot);
	DropNonFiniteOriginalPosition(Node.Snapshot);
	BuildPorts(Node, SourceNode);
	const int32 NodeIndex = Nodes.Add(MoveTemp(Node));
	NodeByKey.Add(SourceNode.Key, NodeIndex);
	bHasAuthoredLayout |= Nodes[NodeIndex].Snapshot.bHasOriginalPosition;
}

void FLayoutBuilder::ClampNodeSize(FNodeSnapshot& Node)
{
	const bool bInvalidWidth = !FMath::IsFinite(Node.Size.X) || Node.Size.X <= 0.0;
	const bool bInvalidHeight = !FMath::IsFinite(Node.Size.Y) || Node.Size.Y <= 0.0;
	if (!bInvalidWidth && !bInvalidHeight) { return; }
	Node.Size.X = bInvalidWidth ? 1.0 : Node.Size.X;
	Node.Size.Y = bInvalidHeight ? 1.0 : Node.Size.Y;
	AddDiagnostic(
		EDiagnosticSeverity::Warning,
		EDiagnosticCode::InvalidNodeGeometry,
		Node.Key.Value,
		TEXT("Non-finite or non-positive node dimensions were clamped to one layout unit.")
	);
}

void FLayoutBuilder::DropNonFiniteOriginalPosition(FNodeSnapshot& Node)
{
	const bool bFinite = FMath::IsFinite(Node.OriginalPosition.X) && FMath::IsFinite(Node.OriginalPosition.Y);
	if (!Node.bHasOriginalPosition || bFinite) { return; }
	Node.OriginalPosition = FVector2D::ZeroVector;
	Node.bHasOriginalPosition = false;
	AddDiagnostic(
		EDiagnosticSeverity::Warning,
		EDiagnosticCode::InvalidNodeGeometry,
		Node.Key.Value,
		TEXT("A non-finite authored position was ignored.")
	);
}

TOptional<FLayoutBuilder::FResolvedEndpoint> FLayoutBuilder::ResolveEndpoint(
	const FPortReference& Reference, const EPortDirection Direction, const EPortKind Kind, const FString& EdgeKey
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
		return {};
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
		return {};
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
		return {};
	}
	return FResolvedEndpoint{ *FoundNode, *FoundPort };
}

namespace
{
template<typename TEdgeSnapshot>
[[nodiscard]]
TArray<int32> EdgeIndicesByStableKey(const TArray<TEdgeSnapshot>& Edges)
{
	TArray<int32> EdgeIndices;
	for (int32 Index = 0; Index < Edges.Num(); ++Index)
	{
		EdgeIndices.Add(Index);
	}
	EdgeIndices.Sort(
		[&Edges](const int32 A, const int32 B)
		{
			const FString& Left = Edges[A].Key.Value;
			const FString& Right = Edges[B].Key.Value;
			return StableEqual(Left, Right) ? A < B : StableLess(Left, Right);
		}
	);
	return EdgeIndices;
}
} // namespace

template<typename TEdgeSnapshot>
void FLayoutBuilder::BuildEdges(
	const TArray<TEdgeSnapshot>& Edges, const TEdgeFamily<TEdgeSnapshot>& Family, const TMap<FEdgeKey, int32>& EdgeKeyCounts
)
{
	for (const int32 SourceIndex : EdgeIndicesByStableKey(Edges))
	{
		const TEdgeSnapshot& SourceEdge = Edges[SourceIndex];
		if (CheckEdgeKey(SourceEdge.Key, EdgeKeyCounts, Family.KeyCheck) == EEdgeKeyUse::Omitted) { continue; }
		const TOptional<FResolvedEdgeEnds> Ends =
			ResolveEdgeEnds(SourceEdge.Source, SourceEdge.Target, Family.Kind, SourceEdge.Key.Value);
		if (Ends.IsSet()) { (this->*Family.AddState)(SourceEdge, *Ends); }
	}
}

FLayoutBuilder::EEdgeKeyUse FLayoutBuilder::CheckEdgeKey(
	const FEdgeKey& Key, const TMap<FEdgeKey, int32>& EdgeKeyCounts, const FEdgeKeyCheck& Check
)
{
	if (!Key.IsValid())
	{
		AddDiagnostic(
			EDiagnosticSeverity::Error, EDiagnosticCode::EmptyStableKey, Check.EmptyKeySubject, Check.EmptyKeyMessage
		);
		return EEdgeKeyUse::Omitted;
	}
	const int32* Count = EdgeKeyCounts.Find(Key);
	if (Count == nullptr || *Count <= 1) { return EEdgeKeyUse::Usable; }
	if (!ReportedDuplicateEdgeKeys.Contains(Key))
	{
		ReportedDuplicateEdgeKeys.Add(Key);
		AddDiagnostic(
			EDiagnosticSeverity::Error,
			EDiagnosticCode::DuplicateStableKey,
			Key.Value,
			TEXT("Duplicate edge keys are ambiguous; all edges with this key were omitted.")
		);
	}
	return EEdgeKeyUse::Omitted;
}

TOptional<FLayoutBuilder::FResolvedEdgeEnds> FLayoutBuilder::ResolveEdgeEnds(
	const FPortReference& Source, const FPortReference& Target, const EPortKind Kind, const FString& EdgeKey
)
{
	const TOptional<FResolvedEndpoint> SourceEnd = ResolveEndpoint(Source, EPortDirection::Output, Kind, EdgeKey);
	const TOptional<FResolvedEndpoint> TargetEnd = ResolveEndpoint(Target, EPortDirection::Input, Kind, EdgeKey);
	if (!SourceEnd.IsSet() || !TargetEnd.IsSet()) { return {}; }
	return FResolvedEdgeEnds{ *SourceEnd, *TargetEnd };
}

void FLayoutBuilder::AddExecutionEdgeState(const FExecutionEdgeSnapshot& SourceEdge, const FResolvedEdgeEnds& Ends)
{
	FExecutionEdgeState Edge;
	Edge.Snapshot = SourceEdge;
	Edge.SourceNode = Ends.Source.Node;
	Edge.SourcePort = Ends.Source.Port;
	Edge.TargetNode = Ends.Target.Node;
	Edge.TargetPort = Ends.Target.Port;
	const int32 PortOrder = GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.SemanticOrder;
	Edge.EffectiveBranchOrder = SourceEdge.BranchOrder == INDEX_NONE ? PortOrder : SourceEdge.BranchOrder;
	const int32 EdgeIndex = ExecutionEdges.Add(MoveTemp(Edge));
	Nodes[Ends.Source.Node].ExecutionOut.Add(EdgeIndex);
	Nodes[Ends.Target.Node].ExecutionIn.Add(EdgeIndex);
}

void FLayoutBuilder::AddDataEdgeState(const FDataEdgeSnapshot& SourceEdge, const FResolvedEdgeEnds& Ends)
{
	FDataEdgeState Edge;
	Edge.Snapshot = SourceEdge;
	Edge.SourceNode = Ends.Source.Node;
	Edge.SourcePort = Ends.Source.Port;
	Edge.TargetNode = Ends.Target.Node;
	Edge.TargetPort = Ends.Target.Port;
	const int32 EdgeIndex = DataEdges.Add(MoveTemp(Edge));
	Nodes[Ends.Source.Node].DataOut.Add(EdgeIndex);
	Nodes[Ends.Target.Node].DataIn.Add(EdgeIndex);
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
	BuildEdges(
		Snapshot.ExecutionEdges,
		TEdgeFamily<FExecutionEdgeSnapshot>{
			EPortKind::Execution,
			{ TEXT("<execution-edge>"), TEXT("An execution edge has an empty stable key and was omitted.") },
			&FLayoutBuilder::AddExecutionEdgeState
    },
		EdgeKeyCounts
	);
	BuildEdges(
		Snapshot.DataEdges,
		TEdgeFamily<FDataEdgeSnapshot>{
			EPortKind::Data,
			{ TEXT("<data-edge>"), TEXT("A data edge has an empty stable key and was omitted.") },
			&FLayoutBuilder::AddDataEdgeState
    },
		EdgeKeyCounts
	);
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
	const TArray<TArray<int32>> ExecutionNeighbours = SortedNeighbours(ExecutionEdges);
	const TArray<TArray<int32>> DataNeighbours = SortedNeighbours(DataEdges);
	const TArray<int32> ReadingOrder = NodesInReadingOrder();
	for (const int32 StartNode : ReadingOrder)
	{
		if (!IsExecutionParticipant(Nodes[StartNode]) || Nodes[StartNode].Component != INDEX_NONE) { continue; }
		FloodComponent(StartNode, ExecutionNeighbours);
	}
	if (IsPreserveMode()) { AttachProvidersToNearestReader(ReadingOrder); }
	else
	{
		AttachProvidersToEarliestReader(ReadingOrder);
	}
	for (const int32 StartNode : ReadingOrder)
	{
		if (Nodes[StartNode].Component == INDEX_NONE) { FloodComponent(StartNode, DataNeighbours); }
	}
	for (FComponentState& Component : Components)
	{
		FinishComponent(Component);
	}
	ReorderComponents(ComponentLayoutOrder());
	ShareAuthoredAnchorX();
}

template<typename EdgeType>
TArray<TArray<int32>> FLayoutBuilder::SortedNeighbours(const TArray<EdgeType>& Edges) const
{
	TArray<TArray<int32>> Neighbours;
	Neighbours.SetNum(Nodes.Num());
	for (const EdgeType& Edge : Edges)
	{
		Neighbours[Edge.SourceNode].AddUnique(Edge.TargetNode);
		Neighbours[Edge.TargetNode].AddUnique(Edge.SourceNode);
	}
	for (TArray<int32>& NodeNeighbours : Neighbours)
	{
		NodeNeighbours.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });
	}
	return Neighbours;
}

TArray<int32> FLayoutBuilder::NodesInReadingOrder() const
{
	TArray<int32> ReadingOrder;
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		ReadingOrder.Add(NodeIndex);
	}
	ReadingOrder.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });
	return ReadingOrder;
}

void FLayoutBuilder::FloodComponent(const int32 StartNode, const TArray<TArray<int32>>& Neighbours)
{
	const int32 ComponentIndex = Components.AddDefaulted();
	TArray<int32> Queue{ StartNode };
	Nodes[StartNode].Component = ComponentIndex;
	for (int32 Head = 0; Head < Queue.Num(); ++Head)
	{
		const int32 NodeIndex = Queue[Head];
		Components[ComponentIndex].Nodes.Add(NodeIndex);
		for (const int32 Neighbour : Neighbours[NodeIndex])
		{
			if (Nodes[Neighbour].Component != INDEX_NONE) { continue; }
			Nodes[Neighbour].Component = ComponentIndex;
			Queue.Add(Neighbour);
		}
	}
}

void FLayoutBuilder::AttachProvidersToNearestReader(const TConstArrayView<int32> ReadingOrder)
{
	bool bAttachedProvider = true;
	while (bAttachedProvider)
	{
		bAttachedProvider = false;
		for (const int32 NodeIndex : ReadingOrder)
		{
			if (Nodes[NodeIndex].Component != INDEX_NONE) { continue; }
			const TArray<int32> PlacedTargets = PlacedDataTargetsByDistance(NodeIndex);
			if (PlacedTargets.IsEmpty()) { continue; }
			const int32 ComponentIndex = Nodes[PlacedTargets[0]].Component;
			Nodes[NodeIndex].Component = ComponentIndex;
			Components[ComponentIndex].Nodes.Add(NodeIndex);
			bAttachedProvider = true;
		}
	}
}

TArray<int32> FLayoutBuilder::PlacedDataTargetsByDistance(const int32 NodeIndex) const
{
	TArray<int32> PlacedTargets;
	for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
	{
		const int32 TargetNode = DataEdges[EdgeIndex].TargetNode;
		if (Nodes[TargetNode].Component != INDEX_NONE) { PlacedTargets.AddUnique(TargetNode); }
	}
	PlacedTargets.Sort([this, NodeIndex](const int32 A, const int32 B) { return IsNearerTarget(NodeIndex, A, B); });
	return PlacedTargets;
}

bool FLayoutBuilder::IsNearerTarget(const int32 Source, const int32 A, const int32 B) const
{
	const FNodeSnapshot& From = Nodes[Source].Snapshot;
	const FNodeSnapshot& Left = Nodes[A].Snapshot;
	const FNodeSnapshot& Right = Nodes[B].Snapshot;
	if (From.bHasOriginalPosition && Left.bHasOriginalPosition && Right.bHasOriginalPosition)
	{
		const double LeftDistance = FVector2D::DistSquared(From.OriginalPosition, Left.OriginalPosition);
		const double RightDistance = FVector2D::DistSquared(From.OriginalPosition, Right.OriginalPosition);
		if (LeftDistance != RightDistance) { return LeftDistance < RightDistance; }
	}
	return AuthoredNodeLess(A, B);
}

void FLayoutBuilder::FinishComponent(FComponentState& Component)
{
	Component.Nodes.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });
	Component.StableKey = SmallestNodeKey(Component.Nodes);
	ResolveComponentRoots(Component);
	const FNodeSnapshot& Anchor = Nodes[Component.AnchorNode].Snapshot;
	Component.bHasAuthoredAnchor = Anchor.bHasOriginalPosition;
	Component.AuthoredAnchor = Anchor.OriginalPosition;
}

FString FLayoutBuilder::SmallestNodeKey(const TConstArrayView<int32> ComponentNodes) const
{
	FString Smallest = Nodes[ComponentNodes[0]].Snapshot.Key.Value;
	for (const int32 NodeIndex : ComponentNodes)
	{
		const FString& NodeKey = Nodes[NodeIndex].Snapshot.Key.Value;
		if (StableLess(NodeKey, Smallest)) { Smallest = NodeKey; }
	}
	return Smallest;
}

TArray<int32> FLayoutBuilder::ComponentLayoutOrder() const
{
	TArray<int32> ComponentOrder = OrderComponentsForReading();
	if (IsPreserveMode())
	{
		ComponentOrder.Sort([this](const int32 A, const int32 B)
							{ return AuthoredComponentLess(Components[A], Components[B]); });
	}
	return ComponentOrder;
}

bool FLayoutBuilder::AuthoredComponentLess(const FComponentState& Left, const FComponentState& Right)
{
	if (Left.bHasAuthoredAnchor != Right.bHasAuthoredAnchor) { return Left.bHasAuthoredAnchor; }
	if (Left.bHasAuthoredAnchor)
	{
		if (Left.AuthoredAnchor.Y != Right.AuthoredAnchor.Y) { return Left.AuthoredAnchor.Y < Right.AuthoredAnchor.Y; }
		if (Left.AuthoredAnchor.X != Right.AuthoredAnchor.X) { return Left.AuthoredAnchor.X < Right.AuthoredAnchor.X; }
	}
	return StableLess(Left.StableKey, Right.StableKey);
}

void FLayoutBuilder::ReorderComponents(const TConstArrayView<int32> ComponentOrder)
{
	TArray<FComponentState> Reordered;
	Reordered.Reserve(Components.Num());
	for (const int32 OldComponentIndex : ComponentOrder)
	{
		const int32 NewComponentIndex = Reordered.Num();
		Reordered.Add(MoveTemp(Components[OldComponentIndex]));
		for (const int32 NodeIndex : Reordered.Last().Nodes)
		{
			Nodes[NodeIndex].Component = NewComponentIndex;
		}
	}
	Components = MoveTemp(Reordered);
}

void FLayoutBuilder::ShareAuthoredAnchorX()
{
	TArray<int32> ComponentsByAnchorX;
	TArray<double> AuthoredRootXs;
	for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
	{
		const FComponentState& Component = Components[ComponentIndex];
		if (!Component.bHasAuthoredAnchor || Component.AnchorNode == INDEX_NONE) { continue; }
		if (!HasExecutionOutput(Component.AnchorNode)) { continue; }
		ComponentsByAnchorX.Add(ComponentIndex);
		AuthoredRootXs.Add(Component.AuthoredAnchor.X);
	}
	if (ComponentsByAnchorX.IsEmpty()) { return; }
	const double SharedAnchorX = SnapNearest(Median(MoveTemp(AuthoredRootXs)), LayoutCell());
	for (const int32 ComponentIndex : ComponentsByAnchorX)
	{
		Components[ComponentIndex].AuthoredAnchor.X = SharedAnchorX;
	}
}

bool FLayoutBuilder::HasExecutionOutput(const int32 NodeIndex) const
{
	return Nodes[NodeIndex].Ports.ContainsByPredicate(
		[](const FPortState& Port)
		{ return Port.Snapshot.Kind == EPortKind::Execution && Port.Snapshot.Direction == EPortDirection::Output; }
	);
}

namespace
{
void PopScc(const int32 NodeIndex, FTarjanState& State)
{
	TArray<int32>& SccNodes = State.FoundSccs.AddDefaulted_GetRef();
	while (!State.Stack.IsEmpty())
	{
		const int32 Popped = State.Stack.Pop(EAllowShrinking::No);
		State.OnStack[Popped] = false;
		SccNodes.Add(Popped);
		if (Popped == NodeIndex) { break; }
	}
}
} // namespace

void FLayoutBuilder::VisitTarjan(const int32 NodeIndex, FTarjanState& State)
{
	State.Indices[NodeIndex] = State.NextIndex;
	State.LowLinks[NodeIndex] = State.NextIndex;
	++State.NextIndex;
	State.Stack.Add(NodeIndex);
	State.OnStack[NodeIndex] = true;
	int32 Previous = INDEX_NONE;
	for (const int32 Successor : SortedExecutionSuccessors(NodeIndex))
	{
		if (Successor == Previous) { continue; }
		Previous = Successor;
		if (State.Indices[Successor] == INDEX_NONE)
		{
			VisitTarjan(Successor, State);
			State.LowLinks[NodeIndex] = FMath::Min(State.LowLinks[NodeIndex], State.LowLinks[Successor]);
		}
		else if (State.OnStack[Successor])
		{
			State.LowLinks[NodeIndex] = FMath::Min(State.LowLinks[NodeIndex], State.Indices[Successor]);
		}
	}
	if (State.LowLinks[NodeIndex] == State.Indices[NodeIndex]) { PopScc(NodeIndex, State); }
}

TArray<int32> FLayoutBuilder::SortedExecutionSuccessors(const int32 NodeIndex) const
{
	TArray<int32> Successors;
	for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
	{
		Successors.Add(ExecutionEdges[EdgeIndex].TargetNode);
	}
	Successors.Sort([this](const int32 A, const int32 B)
					{ return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value); });
	return Successors;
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
	FTarjanState State(Nodes.Num());
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (IsExecutionParticipant(Nodes[NodeIndex]) && State.Indices[NodeIndex] == INDEX_NONE)
		{
			VisitTarjan(NodeIndex, State);
		}
	}
	NormalizeSccs(MoveTemp(State.FoundSccs));
	for (const FSccState& Scc : Sccs)
	{
		if (!IsCycleScc(Scc)) { continue; }
		++Plan.Statistics.CondensedExecutionCycleCount;
		AddDiagnostic(
			EDiagnosticSeverity::Information,
			EDiagnosticCode::ExecutionCycleCondensed,
			Scc.StableKey,
			FString::Printf(TEXT("Condensed an execution cycle containing %d node(s)."), Scc.Nodes.Num())
		);
	}
}

bool FLayoutBuilder::IsCycleScc(const FSccState& Scc) const
{
	if (Scc.Nodes.Num() > 1) { return true; }
	const int32 NodeIndex = Scc.Nodes[0];
	return Nodes[NodeIndex].ExecutionOut.ContainsByPredicate(
		[this, NodeIndex](const int32 EdgeIndex) { return ExecutionEdges[EdgeIndex].TargetNode == NodeIndex; }
	);
}

void FLayoutBuilder::RankExecutionSccs()
{
	LinkSccs();
	TArray<int32> Ready = SccsWithoutInputs();
	const TArray<int32> FloatingStarts =
		Ready.FilterByPredicate([this](const int32 SccIndex) { return IsFloatingStartScc(Sccs[SccIndex]); });
	RankSccsTopologically(MoveTemp(Ready));
	if (Settings.bFloatingStartsBesideReader) { PlaceFloatingStartsBesideReaders(FloatingStarts); }
	CopySccRanksToNodes();
}

void FLayoutBuilder::LinkSccs()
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
}

TArray<int32> FLayoutBuilder::SccsWithoutInputs() const
{
	TArray<int32> Sources;
	for (int32 SccIndex = 0; SccIndex < Sccs.Num(); ++SccIndex)
	{
		if (Sccs[SccIndex].InDegree == 0) { Sources.Add(SccIndex); }
	}
	return Sources;
}

bool FLayoutBuilder::IsFloatingStartScc(const FSccState& Scc) const
{
	return Scc.Nodes.Num() == 1 && !Scc.Out.IsEmpty()
		&& Nodes[Scc.Nodes[0]].Ports.ContainsByPredicate(
			[](const FPortState& Port)
			{ return Port.Snapshot.Kind == EPortKind::Execution && Port.Snapshot.Direction == EPortDirection::Input; }
		);
}

void FLayoutBuilder::RankSccsTopologically(TArray<int32> Ready)
{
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
}

void FLayoutBuilder::PlaceFloatingStartsBesideReaders(const TConstArrayView<int32> FloatingStarts)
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

void FLayoutBuilder::CopySccRanksToNodes()
{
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
	if (!UsesDocumentRule(EDocumentRule::RankLoopBodies)
		|| !Sccs.ContainsByPredicate([](const FSccState& Scc) { return Scc.Nodes.Num() > 1; }))
	{
		return;
	}
	const FForwardExecutionGraph Forward = ForwardExecutionGraph(FindLoopBackEdges());
	TArray<int32> NodeRanks = LongestPathRanks(Forward.Out, Forward.InDegree);
	if (Settings.bFloatingStartsBesideReader) { PullFloatingStartsBesideReaders(Forward.Out, NodeRanks); }
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (IsExecutionParticipant(Nodes[NodeIndex])) { Nodes[NodeIndex].Rank = NodeRanks[NodeIndex]; }
	}
}

TSet<int32> FLayoutBuilder::FindLoopBackEdges() const
{
	TSet<int32> BackEdges;
	for (const FSccState& Scc : Sccs)
	{
		if (Scc.Nodes.Num() == 1) { AddSelfLoops(Scc.Nodes[0], BackEdges); }
		else
		{
			AddSccBackEdges(Scc, BackEdges);
		}
	}
	return BackEdges;
}

void FLayoutBuilder::AddSelfLoops(const int32 NodeIndex, TSet<int32>& BackEdges) const
{
	for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
	{
		if (ExecutionEdges[EdgeIndex].TargetNode == NodeIndex) { BackEdges.Add(EdgeIndex); }
	}
}

void FLayoutBuilder::AddSccBackEdges(const FSccState& Scc, TSet<int32>& BackEdges) const
{
	const int32 SccIndex = Nodes[Scc.Nodes[0]].Scc;
	TMap<int32, EWalkState> State;
	for (const int32 Entry : SccEntries(Scc, SccIndex))
	{
		if (!State.Contains(Entry)) { WalkSccFrom(Entry, SccIndex, State, BackEdges); }
	}
}

TArray<int32> FLayoutBuilder::SccEntries(const FSccState& Scc, const int32 SccIndex) const
{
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
	return Entries;
}

void FLayoutBuilder::WalkSccFrom(const int32 Entry, const int32 SccIndex, TMap<int32, EWalkState>& State, TSet<int32>& BackEdges) const
{
	TArray<TPair<int32, TArray<int32>>> Walk;
	State.Add(Entry, EWalkState::Open);
	Walk.Emplace(Entry, ExecutionOutInPortOrder(Entry));
	while (!Walk.IsEmpty())
	{
		TPair<int32, TArray<int32>>& Top = Walk.Last();
		if (Top.Value.IsEmpty())
		{
			State.Add(Top.Key, EWalkState::Closed);
			Walk.Pop(EAllowShrinking::No);
			continue;
		}
		const int32 EdgeIndex = Top.Value[0];
		Top.Value.RemoveAt(0, 1, EAllowShrinking::No);
		const int32 Target = ExecutionEdges[EdgeIndex].TargetNode;
		if (Nodes[Target].Scc != SccIndex) { continue; }
		const EWalkState* TargetState = State.Find(Target);
		if (TargetState == nullptr)
		{
			State.Add(Target, EWalkState::Open);
			Walk.Emplace(Target, ExecutionOutInPortOrder(Target));
		}
		else if (*TargetState == EWalkState::Open) { BackEdges.Add(EdgeIndex); }
	}
}

TArray<int32> FLayoutBuilder::ExecutionOutInPortOrder(const int32 NodeIndex) const
{
	TArray<int32> Edges = Nodes[NodeIndex].ExecutionOut;
	Edges.Sort([this](const int32 A, const int32 B) { return ExecutionOutLess(A, B); });
	return Edges;
}

bool FLayoutBuilder::ExecutionOutLess(const int32 A, const int32 B) const
{
	const FExecutionEdgeState& Left = ExecutionEdges[A];
	const FExecutionEdgeState& Right = ExecutionEdges[B];
	const int32 LeftOrder = GetPort(Left.SourceNode, Left.SourcePort).Snapshot.SemanticOrder;
	const int32 RightOrder = GetPort(Right.SourceNode, Right.SourcePort).Snapshot.SemanticOrder;
	if (LeftOrder != RightOrder) { return LeftOrder < RightOrder; }
	return StableLess(Nodes[Left.TargetNode].Snapshot.Key.Value, Nodes[Right.TargetNode].Snapshot.Key.Value);
}

FForwardExecutionGraph FLayoutBuilder::ForwardExecutionGraph(const TSet<int32>& BackEdges) const
{
	FForwardExecutionGraph Forward;
	Forward.Out.SetNum(Nodes.Num());
	Forward.InDegree.Init(0, Nodes.Num());
	for (int32 EdgeIndex = 0; EdgeIndex < ExecutionEdges.Num(); ++EdgeIndex)
	{
		const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		if (BackEdges.Contains(EdgeIndex) || Edge.SourceNode == Edge.TargetNode) { continue; }
		if (Forward.Out[Edge.SourceNode].Contains(Edge.TargetNode)) { continue; }
		Forward.Out[Edge.SourceNode].Add(Edge.TargetNode);
		++Forward.InDegree[Edge.TargetNode];
	}
	return Forward;
}

TArray<int32> FLayoutBuilder::LongestPathRanks(const TArray<TArray<int32>>& Out, TArray<int32> InDegree) const
{
	TArray<int32> NodeRanks;
	NodeRanks.Init(0, Nodes.Num());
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
	return NodeRanks;
}

void FLayoutBuilder::PullFloatingStartsBesideReaders(const TArray<TArray<int32>>& Out, TArray<int32>& NodeRanks) const
{
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		if (!IsFloatingLoopStart(NodeIndex, Out)) { continue; }
		int32 Reader = TNumericLimits<int32>::Max();
		for (const int32 Target : Out[NodeIndex])
		{
			Reader = FMath::Min(Reader, NodeRanks[Target]);
		}
		NodeRanks[NodeIndex] = FMath::Max(NodeRanks[NodeIndex], Reader - 1);
	}
}

bool FLayoutBuilder::IsFloatingLoopStart(const int32 NodeIndex, const TArray<TArray<int32>>& Out) const
{
	const FNodeState& Node = Nodes[NodeIndex];
	const bool bEnteredFromOtherNode =
		Node.ExecutionIn.ContainsByPredicate([this, NodeIndex](const int32 EdgeIndex)
											 { return ExecutionEdges[EdgeIndex].SourceNode != NodeIndex; });
	if (!IsExecutionParticipant(Node) || Node.Scc == INDEX_NONE || Sccs[Node.Scc].Nodes.Num() != 1
		|| bEnteredFromOtherNode || Out[NodeIndex].IsEmpty())
	{
		return false;
	}
	return HasExecutionInput(NodeIndex);
}

bool FLayoutBuilder::HasExecutionInput(const int32 NodeIndex) const
{
	return Nodes[NodeIndex].Ports.ContainsByPredicate(
		[](const FPortState& Port)
		{ return Port.Snapshot.Kind == EPortKind::Execution && Port.Snapshot.Direction == EPortDirection::Input; }
	);
}

void FLayoutBuilder::BuildExecutionVertices()
{
	AddNodeVertices();
	for (int32 EdgeIndex = 0; EdgeIndex < ExecutionEdges.Num(); ++EdgeIndex)
	{
		ChainExecutionEdge(EdgeIndex);
	}
	if (UsesDataVirtualChains()) { BuildDataVirtualChains(); }
	AssignVerticesToComponents();
}

void FLayoutBuilder::AddNodeVertices()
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
}

void FLayoutBuilder::ChainExecutionEdge(const int32 EdgeIndex)
{
	FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
	const int32 SourceVertex = Nodes[Edge.SourceNode].Vertex;
	const int32 TargetVertex = Nodes[Edge.TargetNode].Vertex;
	Edge.Chain.Add(SourceVertex);
	const int32 SourceRank = Vertices[SourceVertex].Rank;
	const int32 TargetRank = Vertices[TargetVertex].Rank;
	for (int32 Rank = SourceRank + 1; Rank < TargetRank; ++Rank)
	{
		Edge.Chain.Add(AddVirtualExecutionVertex(Edge, SourceRank, TargetRank, Rank));
	}
	Edge.Chain.Add(TargetVertex);
	AddExecutionSegments(EdgeIndex);
}

int32 FLayoutBuilder::AddVirtualExecutionVertex(
	const FExecutionEdgeState& Edge, const int32 SourceRank, const int32 TargetRank, const int32 Rank
)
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
	++Plan.Statistics.VirtualNodeCount;
	return Vertices.Add(MoveTemp(Virtual));
}

void FLayoutBuilder::AddExecutionSegments(const int32 EdgeIndex)
{
	const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
	const FPortSnapshot& SourcePort = GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot;
	const FPortSnapshot& TargetPort = GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot;
	for (int32 ChainIndex = 0; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
	{
		const bool bFirst = ChainIndex == 0;
		const bool bLast = ChainIndex + 2 == Edge.Chain.Num();
		FSegmentState Segment;
		Segment.ExecutionEdge = EdgeIndex;
		Segment.SourceVertex = Edge.Chain[ChainIndex];
		Segment.TargetVertex = Edge.Chain[ChainIndex + 1];
		Segment.SourcePortY = bFirst ? SourcePort.Offset.Y : 0.0;
		Segment.TargetPortY = bLast ? TargetPort.Offset.Y : 0.0;
		Segment.SourcePortOrder = bFirst ? SourcePort.SemanticOrder : 0;
		Segment.TargetPortOrder = bLast ? TargetPort.SemanticOrder : 0;
		const int32 SegmentIndex = Segments.Add(MoveTemp(Segment));
		Vertices[Segments[SegmentIndex].SourceVertex].OutSegments.Add(SegmentIndex);
		Vertices[Segments[SegmentIndex].TargetVertex].InSegments.Add(SegmentIndex);
	}
}

void FLayoutBuilder::AssignVerticesToComponents()
{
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
		if (Vertices[VertexIndex].bData) { continue; }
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
		RenumberLayer(Layer, 0);
	}
}

[[nodiscard]]
FVertexState MakeDataVirtualVertex(const FNodeState& Source, const FPortSnapshot& SourcePort, const int32 Rank)
{
	FVertexState Virtual;
	Virtual.StableKey = FString::Printf(TEXT("D|%s|%s|%08d"), *Source.Snapshot.Key.Value, *SourcePort.Key.Value, Rank);
	Virtual.bVirtual = true;
	Virtual.bData = true;
	Virtual.Component = Source.Component;
	Virtual.Rank = Rank;
	return Virtual;
}

void FLayoutBuilder::BuildDataVirtualChains()
{
	GroupLongDataEdgesBySourcePort();
	DataChains.Sort([this](const FDataChainState& A, const FDataChainState& B) { return DataChainLess(A, B); });
	for (int32 ChainIndex = 0; ChainIndex < DataChains.Num(); ++ChainIndex)
	{
		ExpandDataChain(ChainIndex);
	}
}

void FLayoutBuilder::GroupLongDataEdgesBySourcePort()
{
	TMap<uint64, int32> ChainByPort;
	for (int32 EdgeIndex = 0; EdgeIndex < DataEdges.Num(); ++EdgeIndex)
	{
		if (!NeedsDataVirtualChain(DataEdges[EdgeIndex])) { continue; }
		AddEdgeToDataChain(FindOrAddDataChain(ChainByPort, DataEdges[EdgeIndex]), EdgeIndex);
	}
}

bool FLayoutBuilder::NeedsDataVirtualChain(const FDataEdgeState& Edge) const
{
	const FNodeState& Source = Nodes[Edge.SourceNode];
	const FNodeState& Target = Nodes[Edge.TargetNode];
	const bool bBothRanked = Source.Vertex != INDEX_NONE && Target.Vertex != INDEX_NONE;
	if (!bBothRanked || Source.Component != Target.Component) { return false; }
	return Vertices[Target.Vertex].Rank - Vertices[Source.Vertex].Rank >= 2;
}

int32 FLayoutBuilder::FindOrAddDataChain(TMap<uint64, int32>& ChainByPort, const FDataEdgeState& Edge)
{
	const uint64 PortKey = static_cast<uint64>(static_cast<uint32>(Edge.SourceNode)) << 32
						 | static_cast<uint32>(Edge.SourcePort);
	if (const int32* Found = ChainByPort.Find(PortKey)) { return *Found; }
	const int32 ChainIndex = DataChains.AddDefaulted();
	ChainByPort.Add(PortKey, ChainIndex);
	DataChains[ChainIndex].SourceNode = Edge.SourceNode;
	DataChains[ChainIndex].SourcePort = Edge.SourcePort;
	return ChainIndex;
}

void FLayoutBuilder::AddEdgeToDataChain(const int32 ChainIndex, const int32 EdgeIndex)
{
	FDataChainState& Chain = DataChains[ChainIndex];
	const int32 TargetRank = Vertices[Nodes[DataEdges[EdgeIndex].TargetNode].Vertex].Rank;
	Chain.Edges.Add(EdgeIndex);
	Chain.LastRank = FMath::Max(Chain.LastRank, TargetRank - 1);
}

bool FLayoutBuilder::DataChainLess(const FDataChainState& A, const FDataChainState& B) const
{
	if (A.SourceNode != B.SourceNode)
	{
		return StableLess(Nodes[A.SourceNode].Snapshot.Key.Value, Nodes[B.SourceNode].Snapshot.Key.Value);
	}
	const FPortSnapshot& Left = GetPort(A.SourceNode, A.SourcePort).Snapshot;
	const FPortSnapshot& Right = GetPort(B.SourceNode, B.SourcePort).Snapshot;
	if (Left.Offset.Y != Right.Offset.Y) { return Left.Offset.Y < Right.Offset.Y; }
	if (Left.SemanticOrder != Right.SemanticOrder) { return Left.SemanticOrder < Right.SemanticOrder; }
	return StableLess(Left.Key.Value, Right.Key.Value);
}

void FLayoutBuilder::ExpandDataChain(const int32 ChainIndex)
{
	AddVirtualVerticesToDataChain(ChainIndex);
	AddDataChainHops(ChainIndex);
	for (const int32 EdgeIndex : DataChains[ChainIndex].Edges)
	{
		AttachDataEdgeToChain(ChainIndex, EdgeIndex);
	}
}

void FLayoutBuilder::AddVirtualVerticesToDataChain(const int32 ChainIndex)
{
	FDataChainState& Chain = DataChains[ChainIndex];
	const FNodeState& Source = Nodes[Chain.SourceNode];
	const FPortSnapshot& SourcePort = GetPort(Chain.SourceNode, Chain.SourcePort).Snapshot;
	const int32 SourceRank = Vertices[Source.Vertex].Rank;
	Chain.Vertices.Add(Source.Vertex);
	for (int32 Rank = SourceRank + 1; Rank <= Chain.LastRank; ++Rank)
	{
		Chain.Vertices.Add(Vertices.Add(MakeDataVirtualVertex(Source, SourcePort, Rank)));
		++Plan.Statistics.DataVirtualNodeCount;
	}
}

void FLayoutBuilder::AddDataChainHops(const int32 ChainIndex)
{
	FDataChainState& Chain = DataChains[ChainIndex];
	for (int32 Index = 0; Index + 1 < Chain.Vertices.Num(); ++Index)
	{
		Chain.Hops.Add(AddDataHop(ChainIndex, Chain.Vertices[Index], Chain.Vertices[Index + 1]));
	}
	if (Chain.Hops.IsEmpty()) { return; }
	const FPortSnapshot& SourcePort = GetPort(Chain.SourceNode, Chain.SourcePort).Snapshot;
	Segments[Chain.Hops[0]].SourcePortY = SourcePort.Offset.Y;
	Segments[Chain.Hops[0]].SourcePortOrder = SourcePort.SemanticOrder;
}

int32 FLayoutBuilder::AddDataHop(const int32 ChainIndex, const int32 SourceVertex, const int32 TargetVertex)
{
	FSegmentState Segment;
	Segment.DataChain = ChainIndex;
	Segment.SourceVertex = SourceVertex;
	Segment.TargetVertex = TargetVertex;
	const int32 SegmentIndex = Segments.Add(MoveTemp(Segment));
	Vertices[SourceVertex].OutSegments.Add(SegmentIndex);
	Vertices[TargetVertex].InSegments.Add(SegmentIndex);
	return SegmentIndex;
}

void FLayoutBuilder::AttachDataEdgeToChain(const int32 ChainIndex, const int32 EdgeIndex)
{
	const FDataChainState& Chain = DataChains[ChainIndex];
	FDataEdgeState& Edge = DataEdges[EdgeIndex];
	const int32 SourceRank = Vertices[Nodes[Chain.SourceNode].Vertex].Rank;
	const int32 TargetVertex = Nodes[Edge.TargetNode].Vertex;
	const int32 Last = Vertices[TargetVertex].Rank - 1 - SourceRank;
	Edge.Chain = TArray<int32>(Chain.Vertices.GetData(), Last + 1);
	Edge.Chain.Add(TargetVertex);
	Edge.EndHop = AddDataHop(ChainIndex, Chain.Vertices[Last], TargetVertex);
	const FPortSnapshot& TargetPort = GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot;
	Segments[Edge.EndHop].TargetPortY = TargetPort.Offset.Y;
	Segments[Edge.EndHop].TargetPortOrder = TargetPort.SemanticOrder;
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

namespace
{
enum class EMetricOrder : uint8
{
	Before,
	After,
	Tied,
};

template<typename TValue>
[[nodiscard]]
EMetricOrder CompareValues(const TValue& Left, const TValue& Right)
{
	if (Left != Right) { return Left < Right ? EMetricOrder::Before : EMetricOrder::After; }
	return EMetricOrder::Tied;
}

[[nodiscard]]
EMetricOrder CompareNeighbourMetrics(
	const FNeighbourMetric& Left, const FNeighbourMetric& Right, const EOrderingPrimaryMetric PrimaryMetric
)
{
	if (Left.bConnected != Right.bConnected) { return Left.bConnected ? EMetricOrder::Before : EMetricOrder::After; }
	const bool bMedianFirst = PrimaryMetric == EOrderingPrimaryMetric::Median;
	const EMetricOrder Primary =
		CompareValues(bMedianFirst ? Left.Median : Left.Barycenter, bMedianFirst ? Right.Median : Right.Barycenter);
	if (Primary != EMetricOrder::Tied) { return Primary; }
	const EMetricOrder Secondary =
		CompareValues(bMedianFirst ? Left.Barycenter : Left.Median, bMedianFirst ? Right.Barycenter : Right.Median);
	if (Secondary != EMetricOrder::Tied) { return Secondary; }
	return CompareValues(Left.PreviousOrder, Right.PreviousOrder);
}

[[nodiscard]]
double MeanOf(const TArray<double>& Values)
{
	double Sum = 0.0;
	for (const double Value : Values)
	{
		Sum += Value;
	}
	return Sum / static_cast<double>(Values.Num());
}
} // namespace

void FLayoutBuilder::SortLayerByNeighbours(
	TArray<int32>& Layer, const ENeighbourSide NeighbourSide, const EOrderingPrimaryMetric PrimaryMetric
)
{
	TMap<int32, FNeighbourMetric> Metrics;
	for (const int32 VertexIndex : Layer)
	{
		Metrics.Add(VertexIndex, MeasureNeighbours(Vertices[VertexIndex], NeighbourSide));
	}
	Layer.Sort(
		[this, &Metrics, PrimaryMetric](const int32 A, const int32 B)
		{
			const EMetricOrder Order =
				CompareNeighbourMetrics(Metrics.FindChecked(A), Metrics.FindChecked(B), PrimaryMetric);
			if (Order == EMetricOrder::Tied) { return StableLess(Vertices[A].StableKey, Vertices[B].StableKey); }
			return Order == EMetricOrder::Before;
		}
	);
	ApplyHardOrder(Layer);
}

FNeighbourMetric FLayoutBuilder::MeasureNeighbours(const FVertexState& Vertex, const ENeighbourSide NeighbourSide) const
{
	const TArray<double> Values = NeighbourOrderValues(Vertex, NeighbourSide);
	FNeighbourMetric Metric;
	Metric.PreviousOrder = Vertex.Order;
	Metric.bConnected = !Values.IsEmpty();
	if (Metric.bConnected)
	{
		Metric.Barycenter = MeanOf(Values);
		Metric.Median = Private::Median(Values);
	}
	return Metric;
}

TArray<double> FLayoutBuilder::NeighbourOrderValues(const FVertexState& Vertex, const ENeighbourSide NeighbourSide) const
{
	const TArray<int32>& SegmentIndices = NeighbourSide == ENeighbourSide::Incoming ? Vertex.InSegments
																					: Vertex.OutSegments;
	TArray<double> Values;
	for (const int32 SegmentIndex : SegmentIndices)
	{
		if (const TOptional<double> Value = NeighbourOrderValue(Vertex, Segments[SegmentIndex], NeighbourSide))
		{
			Values.Add(*Value);
		}
	}
	return Values;
}

TOptional<double> FLayoutBuilder::NeighbourOrderValue(
	const FVertexState& Vertex, const FSegmentState& Segment, const ENeighbourSide NeighbourSide
) const
{
	if (Segment.DataChain != INDEX_NONE) { return {}; }
	const bool bIncoming = NeighbourSide == ENeighbourSide::Incoming;
	const int32 Neighbour = bIncoming ? Segment.SourceVertex : Segment.TargetVertex;
	const int32 ExpectedRank = bIncoming ? Vertex.Rank - 1 : Vertex.Rank + 1;
	if (Vertices[Neighbour].Rank != ExpectedRank) { return {}; }
	const int32 PortOrder = bIncoming ? Segment.TargetPortOrder : Segment.SourcePortOrder;
	return static_cast<double>(Vertices[Neighbour].Order) + static_cast<double>(PortOrder) * 0.000001;
}

void AddLayerOrderConstraint(const FOrderConstraint& Constraint, FLayerOrderGraph& Graph)
{
	if (!Graph.DesiredOrder.Contains(Constraint.Before) || !Graph.DesiredOrder.Contains(Constraint.After)) { return; }
	Graph.Out.FindOrAdd(Constraint.Before).Add(Constraint.After);
	++Graph.InDegree.FindChecked(Constraint.After);
}

void ReleaseLayerSuccessors(const int32 VertexIndex, FLayerOrderGraph& Graph, TArray<int32>& Ready)
{
	const TArray<int32>* Targets = Graph.Out.Find(VertexIndex);
	if (Targets == nullptr) { return; }
	for (const int32 Target : *Targets)
	{
		int32& TargetDegree = Graph.InDegree.FindChecked(Target);
		--TargetDegree;
		if (TargetDegree == 0) { Ready.Add(Target); }
	}
}

void FLayoutBuilder::ApplyHardOrder(TArray<int32>& Layer)
{
	FLayerOrderGraph Graph = BuildLayerOrderGraph(Layer);
	TArray<int32> Ordered = TopologicalLayerOrder(Layer, Graph);
	if (Ordered.Num() != Layer.Num()) { AppendUnorderedVertices(Layer, Graph, Ordered); }
	Layer = MoveTemp(Ordered);
	RenumberLayer(Layer, 0);
}

FLayerOrderGraph FLayoutBuilder::BuildLayerOrderGraph(const TArray<int32>& Layer) const
{
	FLayerOrderGraph Graph;
	for (int32 Index = 0; Index < Layer.Num(); ++Index)
	{
		Graph.DesiredOrder.Add(Layer[Index], Index);
		Graph.InDegree.Add(Layer[Index], 0);
	}
	for (const TArray<FOrderConstraint>* Set : { &BranchConstraints, &JoinLaneConstraints })
	{
		for (const FOrderConstraint& Constraint : *Set)
		{
			AddLayerOrderConstraint(Constraint, Graph);
		}
	}
	return Graph;
}

void FLayoutBuilder::SortByDesiredOrder(TArray<int32>& Values, const TMap<int32, int32>& DesiredOrder) const
{
	Values.Sort(
		[this, &DesiredOrder](const int32 A, const int32 B)
		{
			const int32 Left = DesiredOrder.FindChecked(A);
			const int32 Right = DesiredOrder.FindChecked(B);
			return Left == Right ? StableLess(Vertices[A].StableKey, Vertices[B].StableKey) : Left < Right;
		}
	);
}

TArray<int32> FLayoutBuilder::TopologicalLayerOrder(const TArray<int32>& Layer, FLayerOrderGraph& Graph) const
{
	TArray<int32> Ready;
	for (const int32 VertexIndex : Layer)
	{
		if (Graph.InDegree.FindChecked(VertexIndex) == 0) { Ready.Add(VertexIndex); }
	}
	TArray<int32> Ordered;
	while (!Ready.IsEmpty())
	{
		SortByDesiredOrder(Ready, Graph.DesiredOrder);
		const int32 VertexIndex = Ready[0];
		Ready.RemoveAt(0, 1, EAllowShrinking::No);
		Ordered.Add(VertexIndex);
		ReleaseLayerSuccessors(VertexIndex, Graph, Ready);
	}
	return Ordered;
}

void FLayoutBuilder::AppendUnorderedVertices(const TArray<int32>& Layer, const FLayerOrderGraph& Graph, TArray<int32>& Ordered)
{
	TArray<int32> Remaining;
	for (const int32 VertexIndex : Layer)
	{
		if (!Ordered.Contains(VertexIndex)) { Remaining.Add(VertexIndex); }
	}
	SortByDesiredOrder(Remaining, Graph.DesiredOrder);
	Ordered.Append(Remaining);
	ReportConflictingLayerOrder(Remaining[0]);
}

void FLayoutBuilder::ReportConflictingLayerOrder(const int32 FirstUnordered)
{
	if (bReportedContradictoryBranchOrder) { return; }
	bReportedContradictoryBranchOrder = true;
	AddDiagnostic(
		EDiagnosticSeverity::Warning,
		EDiagnosticCode::ContradictoryBranchOrder,
		Vertices[FirstUnordered].StableKey,
		TEXT("Branch-output order constraints conflict; the stable desired order broke the cycle.")
	);
}

void FLayoutBuilder::ApplyOrderingSweep(
	FComponentState& Component, const ESweepDirection Direction, const EOrderingPrimaryMetric PrimaryMetric
)
{
	if (Direction == ESweepDirection::Downward)
	{
		for (int32 Rank = 1; Rank < Component.Layers.Num(); ++Rank)
		{
			SortLayerByNeighbours(Component.Layers[Rank], ENeighbourSide::Incoming, PrimaryMetric);
		}
		return;
	}
	for (int32 Rank = Component.Layers.Num() - 2; Rank >= 0; --Rank)
	{
		SortLayerByNeighbours(Component.Layers[Rank], ENeighbourSide::Outgoing, PrimaryMetric);
	}
}

int64 FLayoutBuilder::CountCrossingsBetweenRanks(const FComponentState& Component, const int32 LowerRank) const
{ return CountLayerCrossings(CollectCrossingSegments(Component, LowerRank)); }

TArray<FLayerSegment> FLayoutBuilder::CollectCrossingSegments(const FComponentState& Component, const int32 LowerRank) const
{
	TArray<FLayerSegment> RankSegments;
	for (const int32 VertexIndex : Component.Layers[LowerRank])
	{
		for (const int32 SegmentIndex : Vertices[VertexIndex].OutSegments)
		{
			if (!IsUnchainedSegmentIntoRank(Segments[SegmentIndex], LowerRank + 1)) { continue; }
			RankSegments.Add(MakeLayerSegment(Segments[SegmentIndex]));
		}
	}
	return RankSegments;
}

bool FLayoutBuilder::IsUnchainedSegmentIntoRank(const FSegmentState& Segment, const int32 TargetRank) const
{
	const bool bPartOfDataChain = Segment.DataChain != INDEX_NONE;
	return !bPartOfDataChain && Vertices[Segment.TargetVertex].Rank == TargetRank;
}

FLayerSegment FLayoutBuilder::MakeLayerSegment(const FSegmentState& Segment) const
{
	return FLayerSegment{
		Vertices[Segment.SourceVertex].Order,
		Segment.SourcePortOrder,
		Vertices[Segment.TargetVertex].Order,
		Segment.TargetPortOrder,
	};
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

void FLayoutBuilder::ImproveByAdjacentSwaps(FComponentState& Component, const ESwapScanOrder ScanOrder, int32& RemainingEvaluationBudget)
{
	const int32 LayerCount = Component.Layers.Num();
	for (int32 LayerOffset = 0; LayerOffset < LayerCount && RemainingEvaluationBudget > 0; ++LayerOffset)
	{
		const int32 Rank = ScanOrder == ESwapScanOrder::Reverse ? LayerCount - 1 - LayerOffset : LayerOffset;
		ImproveLayerByAdjacentSwaps(Component, Rank, ScanOrder, RemainingEvaluationBudget);
	}
}

void FLayoutBuilder::ImproveLayerByAdjacentSwaps(
	FComponentState& Component, const int32 Rank, const ESwapScanOrder ScanOrder, int32& RemainingEvaluationBudget
)
{
	const int32 PairCount = Component.Layers[Rank].Num() - 1;
	for (int32 Offset = 0; Offset < PairCount && RemainingEvaluationBudget > 0; ++Offset)
	{
		--RemainingEvaluationBudget;
		const int32 Index = ScanOrder == ESwapScanOrder::Reverse ? PairCount - 1 - Offset : Offset;
		TryAdjacentSwap(Component, Rank, Index);
	}
}

void FLayoutBuilder::TryAdjacentSwap(FComponentState& Component, const int32 Rank, const int32 Index)
{
	TArray<int32>& Layer = Component.Layers[Rank];
	const int64 Before = CrossingsAroundRank(Component, Rank);
	SwapAdjacent(Layer, Index);
	const int64 After = LayerHonorsHardOrder(Layer) ? CrossingsAroundRank(Component, Rank) : Before;
	if (After >= Before) { SwapAdjacent(Layer, Index); }
}

int64 FLayoutBuilder::CrossingsAroundRank(const FComponentState& Component, const int32 Rank) const
{
	int64 Crossings = 0;
	if (Rank > 0) { Crossings += CountCrossingsBetweenRanks(Component, Rank - 1); }
	if (Rank + 1 < Component.Layers.Num()) { Crossings += CountCrossingsBetweenRanks(Component, Rank); }
	return Crossings;
}

void FLayoutBuilder::SwapAdjacent(TArray<int32>& Layer, const int32 Index)
{
	Swap(Layer[Index], Layer[Index + 1]);
	Vertices[Layer[Index]].Order = Index;
	Vertices[Layer[Index + 1]].Order = Index + 1;
}

void FLayoutBuilder::OrderExecutionLayers()
{
	for (FComponentState& Component : Components)
	{
		if (Component.Layers.IsEmpty()) { continue; }
		OrderComponentLayers(Component);
	}
}

void FLayoutBuilder::OrderComponentLayers(FComponentState& Component)
{
	for (TArray<int32>& Layer : Component.Layers)
	{
		ApplyHardOrder(Layer);
	}
	KeepFewestCrossingSweeps(Component);
	for (const TArray<int32>& Layer : Component.Layers)
	{
		RenumberLayer(Layer, 0);
	}
	ImproveBySwapPasses(Component);
}

void FLayoutBuilder::KeepFewestCrossingSweeps(FComponentState& Component)
{
	const int64 InitialCrossings = CountCrossings(Component);
	Plan.Statistics.InitialExecutionCrossings += InitialCrossings;
	int64 BestCrossings = InitialCrossings;
	TArray<TArray<int32>> BestLayers = Component.Layers;
	for (int32 Sweep = 0; Sweep < Settings.OrderingSweeps; ++Sweep)
	{
		ApplySweepPair(Component, Sweep);
		const int64 Crossings = CountCrossings(Component);
		if (Crossings < BestCrossings)
		{
			BestCrossings = Crossings;
			BestLayers = Component.Layers;
		}
	}
	Component.Layers = MoveTemp(BestLayers);
}

void FLayoutBuilder::ApplySweepPair(FComponentState& Component, const int32 Sweep)
{
	const bool bMedianFirst = Sweep % 2 != 0;
	ApplyOrderingSweep(
		Component, ESweepDirection::Downward, bMedianFirst ? EOrderingPrimaryMetric::Median : EOrderingPrimaryMetric::Barycenter
	);
	ApplyOrderingSweep(
		Component, ESweepDirection::Upward, bMedianFirst ? EOrderingPrimaryMetric::Barycenter : EOrderingPrimaryMetric::Median
	);
}

void FLayoutBuilder::ImproveBySwapPasses(FComponentState& Component)
{
	int32 RemainingEvaluationBudget = Settings.AdjacentSwapEvaluationBudget;
	for (int32 Pass = 0; Pass < Settings.AdjacentSwapPasses && RemainingEvaluationBudget > 0; ++Pass)
	{
		ImproveByAdjacentSwaps(
			Component, Pass % 2 != 0 ? ESwapScanOrder::Reverse : ESwapScanOrder::Forward, RemainingEvaluationBudget
		);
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

void FLayoutBuilder::OrderDataDummies(FComponentState& Component)
{
	const TArray<TArray<int32>> DummiesByRank = DataDummiesByRank(Component);
	if (Algo::AllOf(DummiesByRank, [](const TArray<int32>& Dummies) { return Dummies.IsEmpty(); })) { return; }
	const TArray<FAlignmentBlock> Blocks = SelectAlignmentBlocks(Component, EBlockClaims::ExecutionOnly);
	const TArray<int32> ComponentChains = ComponentDataChains(Nodes[Component.Nodes[0]].Component);
	MarkUpperReaders(ComponentChains, Blocks);
	ChooseDataLaneSides(ComponentChains);
	const FDummyAnchors Anchors = AnchorDataDummies(Component, DummiesByRank, Blocks);
	PlaceFreeDataDummies(Component, Anchors);
}

TArray<TArray<int32>> FLayoutBuilder::DataDummiesByRank(const FComponentState& Component) const
{
	TArray<TArray<int32>> DummiesByRank;
	DummiesByRank.SetNum(Component.Layers.Num());
	for (const int32 VertexIndex : Component.Vertices)
	{
		if (Vertices[VertexIndex].bData) { DummiesByRank[Vertices[VertexIndex].Rank].Add(VertexIndex); }
	}
	return DummiesByRank;
}

TArray<int32> FLayoutBuilder::ComponentDataChains(const int32 ComponentIndex) const
{
	TArray<int32> ComponentChains;
	for (int32 ChainIndex = 0; ChainIndex < DataChains.Num(); ++ChainIndex)
	{
		if (Nodes[DataChains[ChainIndex].SourceNode].Component == ComponentIndex) { ComponentChains.Add(ChainIndex); }
	}
	return ComponentChains;
}

int32 FLayoutBuilder::SpineVertexAt(const TConstArrayView<FAlignmentBlock> Blocks, const int32 SourceVertex, const int32 Rank) const
{
	const FAlignmentBlock& Block = Blocks[Vertices[SourceVertex].AlignmentBlock];
	const int32 Index = Rank - Vertices[Block.Vertices[0]].Rank;
	if (Index < 0 || Index >= Block.Vertices.Num() || Vertices[Block.Vertices[Index]].Rank != Rank)
	{
		return INDEX_NONE;
	}
	return Block.Vertices[Index];
}

void FLayoutBuilder::MarkUpperReaders(const TConstArrayView<int32> ComponentChains, const TConstArrayView<FAlignmentBlock> Blocks)
{
	for (const int32 ChainIndex : ComponentChains)
	{
		for (const int32 EdgeIndex : DataChains[ChainIndex].Edges)
		{
			FDataEdgeState& Edge = DataEdges[EdgeIndex];
			const int32 Reader = Nodes[Edge.TargetNode].Vertex;
			const int32 Spine = SpineVertexAt(Blocks, DataChains[ChainIndex].Vertices[0], Vertices[Reader].Rank);
			Edge.bUpperReader = Spine != INDEX_NONE && Spine != Reader && Vertices[Reader].Order < Vertices[Spine].Order;
		}
	}
}

void FLayoutBuilder::ChooseDataLaneSides(const TConstArrayView<int32> ComponentChains)
{
	FDisjointSets Bundles = BundleChainsBySharedReader(ComponentChains);
	const FBundleTally Tally = TallyBundles(ComponentChains, Bundles);
	for (int32 Index = 0; Index < ComponentChains.Num(); ++Index)
	{
		FDataChainState& Chain = DataChains[ComponentChains[Index]];
		const int32 Root = Bundles.Find(Index);
		if (Tally.Size[Root] > 1) { Chain.Side = Tally.AllUpper[Root] ? EDataLaneSide::Up : EDataLaneSide::Down; }
		else
		{
			Chain.Side = LoneChainSide(Chain);
		}
	}
}

FDisjointSets FLayoutBuilder::BundleChainsBySharedReader(const TConstArrayView<int32> ComponentChains) const
{
	FDisjointSets Bundles(ComponentChains.Num());
	for (int32 Left = 0; Left < ComponentChains.Num(); ++Left)
	{
		const FDataChainState& A = DataChains[ComponentChains[Left]];
		for (int32 Right = Left + 1; Right < ComponentChains.Num(); ++Right)
		{
			const FDataChainState& B = DataChains[ComponentChains[Right]];
			if (A.SourceNode != B.SourceNode || !SharesReader(A, B)) { continue; }
			const int32 LeftRoot = Bundles.Find(Left);
			const int32 RightRoot = Bundles.Find(Right);
			Bundles.Attach(RightRoot, LeftRoot);
		}
	}
	return Bundles;
}

bool FLayoutBuilder::SharesReader(const FDataChainState& A, const FDataChainState& B) const
{
	return A.Edges.ContainsByPredicate(
		[this, &B](const int32 EdgeA)
		{
			return B.Edges.ContainsByPredicate([this, EdgeA](const int32 EdgeB)
											   { return DataEdges[EdgeA].TargetNode == DataEdges[EdgeB].TargetNode; });
		}
	);
}

FBundleTally FLayoutBuilder::TallyBundles(const TConstArrayView<int32> ComponentChains, FDisjointSets& Bundles) const
{
	FBundleTally Tally;
	Tally.Size.Init(0, ComponentChains.Num());
	Tally.AllUpper.Init(true, ComponentChains.Num());
	for (int32 Index = 0; Index < ComponentChains.Num(); ++Index)
	{
		const FDataChainState& Chain = DataChains[ComponentChains[Index]];
		const bool bHasUpper = Chain.Edges.ContainsByPredicate([this](const int32 EdgeIndex)
															   { return DataEdges[EdgeIndex].bUpperReader; });
		const int32 Root = Bundles.Find(Index);
		++Tally.Size[Root];
		Tally.AllUpper[Root] = Tally.AllUpper[Root] && bHasUpper;
	}
	return Tally;
}

EDataLaneSide FLayoutBuilder::LoneChainSide(const FDataChainState& Chain) const
{
	const bool bAllUpper =
		!Chain.Edges.ContainsByPredicate([this](const int32 EdgeIndex) { return !DataEdges[EdgeIndex].bUpperReader; });
	return bAllUpper ? EDataLaneSide::Up : EDataLaneSide::Free;
}

FDummyAnchors FLayoutBuilder::AnchorDataDummies(
	FComponentState& Component, const TArray<TArray<int32>>& DummiesByRank, const TConstArrayView<FAlignmentBlock> Blocks
)
{
	FDummyAnchors Anchors;
	Anchors.FreeByRank.SetNum(DummiesByRank.Num());
	for (int32 Rank = 0; Rank < DummiesByRank.Num(); ++Rank)
	{
		FRankAnchors RankAnchors = SplitRankDummies(DummiesByRank[Rank], Rank, Blocks);
		Anchors.FreeByRank[Rank] = MoveTemp(RankAnchors.Free);
		if (RankAnchors.Up.IsEmpty() && RankAnchors.Down.IsEmpty()) { continue; }
		SortRankAnchors(RankAnchors);
		InsertAnchoredDummies(Component.Layers[Rank], RankAnchors, Anchors.LaneLocks);
	}
	return Anchors;
}

FRankAnchors FLayoutBuilder::SplitRankDummies(
	const TConstArrayView<int32> Dummies, const int32 Rank, const TConstArrayView<FAlignmentBlock> Blocks
) const
{
	FRankAnchors Anchors;
	for (const int32 Dummy : Dummies)
	{
		const int32 ChainIndex = Segments[Vertices[Dummy].InSegments[0]].DataChain;
		const FDataChainState& Chain = DataChains[ChainIndex];
		const int32 Spine = Chain.Side != EDataLaneSide::Free ? SpineVertexAt(Blocks, Chain.Vertices[0], Rank) : INDEX_NONE;
		if (Spine == INDEX_NONE)
		{
			Anchors.Free.Add(Dummy);
			continue;
		}
		const FAnchoredDummy Anchored{ Dummy, Spine, Vertices[Chain.Vertices[0]].Rank, ChainIndex };
		(Chain.Side == EDataLaneSide::Up ? Anchors.Up : Anchors.Down).Add(Anchored);
	}
	return Anchors;
}

void FLayoutBuilder::SortRankAnchors(FRankAnchors& Anchors)
{
	Anchors.Up.Sort(
		[](const FAnchoredDummy& A, const FAnchoredDummy& B)
		{
			if (A.Spine != B.Spine) { return A.Spine < B.Spine; }
			return A.SourceRank != B.SourceRank ? A.SourceRank < B.SourceRank : A.Chain < B.Chain;
		}
	);
	Anchors.Down.Sort(
		[](const FAnchoredDummy& A, const FAnchoredDummy& B)
		{
			if (A.Spine != B.Spine) { return A.Spine < B.Spine; }
			return A.SourceRank != B.SourceRank ? A.SourceRank > B.SourceRank : A.Chain < B.Chain;
		}
	);
}

void FLayoutBuilder::InsertAnchoredDummies(TArray<int32>& Layer, const FRankAnchors& Anchors, TMap<int32, int32>& LaneLocks)
{
	for (const FAnchoredDummy& Anchored : Anchors.Up)
	{
		Layer.Insert(Anchored.Dummy, Layer.Find(Anchored.Spine));
		LaneLocks.Add(Anchored.Dummy, Anchored.Spine);
		LaneLocks.Add(Anchored.Spine, Anchored.Spine);
	}
	for (int32 Index = Anchors.Down.Num() - 1; Index >= 0; --Index)
	{
		const FAnchoredDummy& Anchored = Anchors.Down[Index];
		Layer.Insert(Anchored.Dummy, Layer.Find(Anchored.Spine) + 1);
		LaneLocks.Add(Anchored.Dummy, Anchored.Spine);
		LaneLocks.Add(Anchored.Spine, Anchored.Spine);
	}
	RenumberLayer(Layer, 0);
}

void FLayoutBuilder::PlaceFreeDataDummies(FComponentState& Component, const FDummyAnchors& Anchors)
{
	for (const TArray<int32>& Dummies : Anchors.FreeByRank)
	{
		for (const int32 Dummy : Dummies)
		{
			PlaceDataDummy(Component, Dummy, Anchors.LaneLocks);
		}
	}
	const int32 RankCount = Anchors.FreeByRank.Num();
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		for (int32 Offset = 0; Offset < RankCount; ++Offset)
		{
			const int32 Rank = Pass == 0 ? RankCount - 1 - Offset : Offset;
			for (const int32 Dummy : Anchors.FreeByRank[Rank])
			{
				PlaceDataDummy(Component, Dummy, Anchors.LaneLocks);
			}
		}
	}
}

void FLayoutBuilder::PlaceDataDummy(FComponentState& Component, const int32 Dummy, const TMap<int32, int32>& LaneLocks)
{
	TArray<int32>& Layer = Component.Layers[Vertices[Dummy].Rank];
	const int32 Previous = Layer.Find(Dummy);
	if (Previous != INDEX_NONE)
	{
		Layer.RemoveAt(Previous, 1, EAllowShrinking::No);
		Vertices[Dummy].Order = INDEX_NONE;
		RenumberLayer(Layer, Previous);
	}
	const int32 Slot = FindDataDummySlot(Component, Dummy, LaneLocks);
	Layer.Insert(Dummy, Slot);
	RenumberLayer(Layer, Slot);
}

void FLayoutBuilder::RenumberLayer(const TArray<int32>& Layer, const int32 FromOrder)
{
	for (int32 Order = FromOrder; Order < Layer.Num(); ++Order)
	{
		Vertices[Layer[Order]].Order = Order;
	}
}

int32 FLayoutBuilder::FindDataDummySlot(const FComponentState& Component, const int32 Dummy, const TMap<int32, int32>& LaneLocks) const
{
	const FVertexState& Vertex = Vertices[Dummy];
	const TArray<int32>& Layer = Component.Layers[Vertex.Rank];
	FDummySlotScan Scan(Layer.Num() + 1);
	ScanIncomingHop(Component, Vertex, Scan);
	for (const int32 OutHop : Vertex.OutSegments)
	{
		ScanOutgoingHop(Component, Vertex, OutHop, Scan);
	}
	return BestDummySlot(Layer, Scan, LaneLocks);
}

double FLayoutBuilder::LayerFraction(const FComponentState& Component, const FVertexState& Neighbour) const
{
	const int32 Denominator = FMath::Max(1, Component.Layers[Neighbour.Rank].Num() - 1);
	return static_cast<double>(Neighbour.Order) / static_cast<double>(Denominator);
}

void FLayoutBuilder::ScanIncomingHop(const FComponentState& Component, const FVertexState& Vertex, FDummySlotScan& Scan) const
{
	const int32 InHop = Vertex.InSegments[0];
	const FSegmentState& In = Segments[InHop];
	const FVertexState& Source = Vertices[In.SourceVertex];
	if (Source.Order == INDEX_NONE) { return; }
	Scan.AddDesired(LayerFraction(Component, Source));
	for (const int32 OtherIndex : Component.Layers[Vertex.Rank - 1])
	{
		const FVertexState& Other = Vertices[OtherIndex];
		for (const int32 SegmentIndex : Other.OutSegments)
		{
			const FSegmentState& Segment = Segments[SegmentIndex];
			const FVertexState& Target = Vertices[Segment.TargetVertex];
			if (SegmentIndex == InHop || Target.Rank != Vertex.Rank || Target.Order == INDEX_NONE) { continue; }
			if (PortEndpointLess(Other.Order, Segment.SourcePortOrder, Source.Order, In.SourcePortOrder))
			{
				Scan.Crossings.AddBefore(Target.Order);
			}
			else if (PortEndpointLess(Source.Order, In.SourcePortOrder, Other.Order, Segment.SourcePortOrder))
			{
				Scan.Crossings.AddAfter(Target.Order);
			}
		}
	}
}

void FLayoutBuilder::ScanOutgoingHop(
	const FComponentState& Component, const FVertexState& Vertex, const int32 OutHop, FDummySlotScan& Scan
) const
{
	const FSegmentState& Out = Segments[OutHop];
	const FVertexState& Successor = Vertices[Out.TargetVertex];
	if (Successor.Order == INDEX_NONE) { return; }
	Scan.AddDesired(LayerFraction(Component, Successor));
	for (const int32 OtherIndex : Component.Layers[Vertex.Rank])
	{
		const FVertexState& Other = Vertices[OtherIndex];
		for (const int32 SegmentIndex : Other.OutSegments)
		{
			const FSegmentState& Segment = Segments[SegmentIndex];
			const FVertexState& Target = Vertices[Segment.TargetVertex];
			if (Target.Rank != Vertex.Rank + 1 || Target.Order == INDEX_NONE) { continue; }
			if (PortEndpointLess(Target.Order, Segment.TargetPortOrder, Successor.Order, Out.TargetPortOrder))
			{
				Scan.Crossings.AddBefore(Other.Order);
			}
			else if (PortEndpointLess(Successor.Order, Out.TargetPortOrder, Target.Order, Segment.TargetPortOrder))
			{
				Scan.Crossings.AddAfter(Other.Order);
			}
		}
	}
}

int32 FLayoutBuilder::BestDummySlot(const TArray<int32>& Layer, const FDummySlotScan& Scan, const TMap<int32, int32>& LaneLocks) const
{
	const double Desired = Scan.DesiredSlot();
	int32 BestSlot = 0;
	int64 BestCrossings = TNumericLimits<int64>::Max();
	double BestDistance = 0.0;
	int64 Crossings = 0;
	for (int32 Slot = 0; Slot < Scan.Crossings.Count(); ++Slot)
	{
		Crossings += Scan.Crossings.DeltaAt(Slot);
		if (SplitsLockedLane(Layer, Slot, LaneLocks)) { continue; }
		const double Distance = FMath::Abs(static_cast<double>(Slot) - Desired);
		if (Crossings < BestCrossings || (Crossings == BestCrossings && Distance < BestDistance))
		{
			BestSlot = Slot;
			BestCrossings = Crossings;
			BestDistance = Distance;
		}
	}
	return BestSlot;
}

TArray<FAlignmentBlock> FLayoutBuilder::SelectAlignmentBlocks(FComponentState& Component, const EBlockClaims Claims)
{
	const TArray<int32> CandidateEdges = AlignmentCandidateEdges(Component);
	FSegmentClaims SegmentClaims(Vertices.Num());
	ClaimExecutionChains(CandidateEdges, SegmentClaims);
	if (UsesDocumentRule(EDocumentRule::ColumnEdgeRouteWaypoints))
	{
		ClaimColumnEdgeHops(CandidateEdges, SegmentClaims);
	}
	if (UsesDataVirtualChains() && Claims != EBlockClaims::ExecutionOnly)
	{
		ClaimDataHops(Component, Claims, SegmentClaims);
	}
	TArray<FAlignmentBlock> Blocks = ChainAlignmentBlocks(Component, SegmentClaims);
	ScoreAlignmentBlocks(Component, Blocks);
	return Blocks;
}

TArray<int32> FLayoutBuilder::AlignmentCandidateEdges(const FComponentState& Component) const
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
	CandidateEdges.Sort([this](const int32 A, const int32 B) { return AlignmentEdgeLess(A, B); });
	return CandidateEdges;
}

bool FLayoutBuilder::AlignmentEdgeLess(const int32 A, const int32 B) const
{
	const FExecutionEdgeState& Left = ExecutionEdges[A];
	const FExecutionEdgeState& Right = ExecutionEdges[B];
	const int32 LeftPreference = AlignmentPreference(Left);
	const int32 RightPreference = AlignmentPreference(Right);
	if (LeftPreference != RightPreference) { return LeftPreference > RightPreference; }
	if (UsesBranchSlices())
	{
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

int32 FLayoutBuilder::AlignmentPreference(const FExecutionEdgeState& Edge) const
{
	if (Edge.Snapshot.bPreferredAlignment) { return 2; }
	const bool bPreferredPort = GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.bPreferredExecutionPort
							 || GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.bPreferredExecutionPort;
	return bPreferredPort ? 1 : 0;
}

void FLayoutBuilder::ClaimExecutionChains(const TConstArrayView<int32> CandidateEdges, FSegmentClaims& Claims) const
{
	for (const int32 EdgeIndex : CandidateEdges)
	{
		if (IsChainFree(ExecutionEdges[EdgeIndex], Claims)) { ClaimChain(EdgeIndex, Claims); }
	}
}

bool FLayoutBuilder::IsChainFree(const FExecutionEdgeState& Edge, const FSegmentClaims& Claims) const
{
	for (int32 ChainIndex = 0; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
	{
		if (Claims.Outgoing[Edge.Chain[ChainIndex]] != INDEX_NONE) { return false; }
		if (Claims.Incoming[Edge.Chain[ChainIndex + 1]] != INDEX_NONE) { return false; }
	}
	return true;
}

void FLayoutBuilder::ClaimChain(const int32 EdgeIndex, FSegmentClaims& Claims) const
{
	const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
	for (int32 ChainIndex = 0; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
	{
		const int32 Source = Edge.Chain[ChainIndex];
		const int32 Target = Edge.Chain[ChainIndex + 1];
		for (const int32 SegmentIndex : Vertices[Source].OutSegments)
		{
			const FSegmentState& Segment = Segments[SegmentIndex];
			if (Segment.ExecutionEdge == EdgeIndex && Segment.TargetVertex == Target)
			{
				Claims.Claim(SegmentIndex, Source, Target);
				break;
			}
		}
	}
}

void FLayoutBuilder::ClaimColumnEdgeHops(const TConstArrayView<int32> CandidateEdges, FSegmentClaims& Claims) const
{
	for (const int32 EdgeIndex : CandidateEdges)
	{
		const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		for (int32 ChainIndex = 1; ChainIndex + 2 < Edge.Chain.Num(); ++ChainIndex)
		{
			const int32 Source = Edge.Chain[ChainIndex];
			const int32 Target = Edge.Chain[ChainIndex + 1];
			if (Claims.Outgoing[Source] != INDEX_NONE || Claims.Incoming[Target] != INDEX_NONE) { continue; }
			for (const int32 SegmentIndex : Vertices[Source].OutSegments)
			{
				if (Segments[SegmentIndex].TargetVertex == Target)
				{
					Claims.Claim(SegmentIndex, Source, Target);
					break;
				}
			}
		}
	}
}

void FLayoutBuilder::ClaimDataHops(const FComponentState& Component, const EBlockClaims BlockClaims, FSegmentClaims& Claims) const
{
	const int32 ComponentIndex = Nodes[Component.Nodes[0]].Component;
	for (const FDataChainState& Chain : DataChains)
	{
		if (Nodes[Chain.SourceNode].Component != ComponentIndex) { continue; }
		for (int32 HopIndex = 1; HopIndex < Chain.Hops.Num(); ++HopIndex)
		{
			(void)ClaimDataHop(Chain.Hops[HopIndex], Claims);
		}
	}
	if (BlockClaims != EBlockClaims::ExecutionAndDataWithoutEndHops)
	{
		for (const FDataChainState& Chain : DataChains)
		{
			if (Nodes[Chain.SourceNode].Component != ComponentIndex) { continue; }
			for (const int32 EndHop : Chain.EndHopPreference)
			{
				if (ClaimDataHop(EndHop, Claims) == EHopClaim::Claimed) { break; }
			}
		}
	}
	for (const FDataChainState& Chain : DataChains)
	{
		if (Nodes[Chain.SourceNode].Component == ComponentIndex) { (void)ClaimDataHop(Chain.Hops[0], Claims); }
	}
}

EHopClaim FLayoutBuilder::ClaimDataHop(const int32 SegmentIndex, FSegmentClaims& Claims) const
{
	const FSegmentState& Segment = Segments[SegmentIndex];
	if (ReleasedDataHops.Contains(SegmentIndex) || Claims.Outgoing[Segment.SourceVertex] != INDEX_NONE
		|| Claims.Incoming[Segment.TargetVertex] != INDEX_NONE)
	{
		return EHopClaim::Taken;
	}
	Claims.Claim(SegmentIndex, Segment.SourceVertex, Segment.TargetVertex);
	return EHopClaim::Claimed;
}

TArray<FAlignmentBlock> FLayoutBuilder::ChainAlignmentBlocks(const FComponentState& Component, const FSegmentClaims& Claims)
{
	const TSet<int32> ComponentVertices(Component.Vertices);
	TArray<FAlignmentBlock> Blocks;
	TSet<int32> Visited;
	for (const int32 StartVertex : Component.Vertices)
	{
		if (Claims.Incoming[StartVertex] != INDEX_NONE || Visited.Contains(StartVertex)) { continue; }
		FAlignmentBlock& Block = Blocks.AddDefaulted_GetRef();
		Block.StableKey = Vertices[StartVertex].StableKey;
		int32 VertexIndex = StartVertex;
		double RelativeY = 0.0;
		while (ComponentVertices.Contains(VertexIndex) && !Visited.Contains(VertexIndex))
		{
			Visited.Add(VertexIndex);
			Vertices[VertexIndex].RelativeY = RelativeY;
			Block.Vertices.Add(VertexIndex);
			const int32 SegmentIndex = Claims.Outgoing[VertexIndex];
			if (SegmentIndex == INDEX_NONE) { break; }
			const FSegmentState& Segment = Segments[SegmentIndex];
			RelativeY += Segment.SourcePortY - Segment.TargetPortY;
			VertexIndex = Segment.TargetVertex;
		}
	}
	for (const int32 VertexIndex : Component.Vertices)
	{
		if (Visited.Contains(VertexIndex)) { continue; }
		FAlignmentBlock& Block = Blocks.AddDefaulted_GetRef();
		Block.StableKey = Vertices[VertexIndex].StableKey;
		Block.Vertices.Add(VertexIndex);
		Vertices[VertexIndex].RelativeY = 0.0;
	}
	return Blocks;
}

void FLayoutBuilder::ScoreAlignmentBlocks(const FComponentState& Component, TArray<FAlignmentBlock>& Blocks)
{
	Blocks.Sort([](const FAlignmentBlock& A, const FAlignmentBlock& B) { return StableLess(A.StableKey, B.StableKey); });
	for (int32 BlockIndex = 0; BlockIndex < Blocks.Num(); ++BlockIndex)
	{
		FAlignmentBlock& Block = Blocks[BlockIndex];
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

TArray<int32> FLayoutBuilder::FindCyclicAlignmentBlocks(const FComponentState& Component, const TArray<FAlignmentBlock>& Blocks) const
{ return BuildBlockOrderGraph(Component, Blocks.Num(), ELayerOrderConstraints::Keep).BlocksOnOrBetweenCycles(); }

void FLayoutBuilder::SplitCyclicDataBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks, const EBlockClaims Claims)
{
	if (FindCyclicAlignmentBlocks(Component, Blocks).IsEmpty()) { return; }
	const FComponentDataHops Hops = CollectComponentDataHops(Component);
	ReleaseHops(Hops.EndHops);
	ReleaseHops(Hops.LaneHops);
	Blocks = SelectAlignmentBlocks(Component, Claims);
	if (!FindCyclicAlignmentBlocks(Component, Blocks).IsEmpty()) { return; }
	ReleasedDataHops.Reset();
	Blocks = SelectAlignmentBlocks(Component, Claims);
	ReleaseHopsUntilAcyclic(Component, Blocks, Claims, Hops);
}

FLayoutBuilder::FComponentDataHops FLayoutBuilder::CollectComponentDataHops(const FComponentState& Component) const
{
	const int32 ComponentIndex = Nodes[Component.Nodes[0]].Component;
	FComponentDataHops Hops;
	for (const FDataChainState& Chain : DataChains)
	{
		if (Nodes[Chain.SourceNode].Component != ComponentIndex) { continue; }
		Hops.EndHops.Add(Chain.Hops[0]);
		for (int32 HopIndex = 1; HopIndex < Chain.Hops.Num(); ++HopIndex)
		{
			Hops.LaneHops.Add(Chain.Hops[HopIndex]);
		}
		for (const int32 EdgeIndex : Chain.Edges)
		{
			Hops.EndHops.Add(DataEdges[EdgeIndex].EndHop);
		}
	}
	return Hops;
}

void FLayoutBuilder::ReleaseHops(const TConstArrayView<int32> Hops)
{
	for (const int32 Hop : Hops)
	{
		ReleasedDataHops.Add(Hop);
	}
}

void FLayoutBuilder::ReleaseHopsUntilAcyclic(
	FComponentState& Component, TArray<FAlignmentBlock>& Blocks, const EBlockClaims Claims, const FComponentDataHops& Hops
)
{
	const int32 MaximumPasses = Hops.EndHops.Num() + Hops.LaneHops.Num() + 1;
	for (int32 Pass = 0; Pass < MaximumPasses; ++Pass)
	{
		const TArray<int32> Cyclic = FindCyclicAlignmentBlocks(Component, Blocks);
		if (Cyclic.IsEmpty()) { return; }
		const TArray<int32> Release = HopsInsideCyclicBlocks(Cyclic, Hops);
		if (Release.IsEmpty()) { break; }
		ReleaseHops(Release);
		Blocks = SelectAlignmentBlocks(Component, Claims);
	}
	ReleaseHops(Hops.EndHops);
	ReleaseHops(Hops.LaneHops);
	Blocks = SelectAlignmentBlocks(Component, Claims);
}

TArray<int32> FLayoutBuilder::HopsInsideCyclicBlocks(const TConstArrayView<int32> Cyclic, const FComponentDataHops& Hops) const
{
	for (const TArray<int32>* HopList : { &Hops.EndHops, &Hops.LaneHops })
	{
		for (const int32 BlockIndex : Cyclic)
		{
			TArray<int32> Inside = UnreleasedHopsInsideBlock(*HopList, BlockIndex);
			if (!Inside.IsEmpty()) { return Inside; }
		}
	}
	return {};
}

TArray<int32> FLayoutBuilder::UnreleasedHopsInsideBlock(const TConstArrayView<int32> Hops, const int32 BlockIndex) const
{
	TArray<int32> Inside;
	for (const int32 SegmentIndex : Hops)
	{
		if (IsUnreleasedHopInsideBlock(SegmentIndex, BlockIndex)) { Inside.Add(SegmentIndex); }
	}
	return Inside;
}

bool FLayoutBuilder::IsUnreleasedHopInsideBlock(const int32 SegmentIndex, const int32 BlockIndex) const
{
	const FSegmentState& Hop = Segments[SegmentIndex];
	return !ReleasedDataHops.Contains(SegmentIndex) && Vertices[Hop.SourceVertex].AlignmentBlock == BlockIndex
		&& Vertices[Hop.TargetVertex].AlignmentBlock == BlockIndex;
}

void FLayoutBuilder::ChooseDataReaders(FComponentState& Component)
{
	ReleasedDataHops.Reset();
	const TArray<int32> ComponentChains = ResetChainPreferencesIn(Component);
	if (ComponentChains.IsEmpty()) { return; }
	TArray<FAlignmentBlock> Blocks = SelectAlignmentBlocks(Component, EBlockClaims::ExecutionAndDataWithoutEndHops);
	CollectEndHopPreferences(ComponentChains, Blocks);
	if (AnyChainHasCompetingReaders(ComponentChains)) { SortEndHopsByTrialRows(Component, Blocks, ComponentChains); }
	ReleasedDataHops.Reset();
}

TArray<int32> FLayoutBuilder::ResetChainPreferencesIn(const FComponentState& Component)
{
	const int32 ComponentIndex = Nodes[Component.Nodes[0]].Component;
	TArray<int32> ComponentChains;
	for (int32 ChainIndex = 0; ChainIndex < DataChains.Num(); ++ChainIndex)
	{
		if (Nodes[DataChains[ChainIndex].SourceNode].Component != ComponentIndex) { continue; }
		DataChains[ChainIndex].EndHopPreference.Reset();
		ComponentChains.Add(ChainIndex);
	}
	return ComponentChains;
}

bool FLayoutBuilder::IsReaderOnChainSide(const FDataChainState& Chain, const FDataEdgeState& Edge)
{
	const bool bWrongSide = (Chain.Side == EDataLaneSide::Up && !Edge.bUpperReader)
						 || (Chain.Side == EDataLaneSide::Down && Edge.bUpperReader);
	return !bWrongSide;
}

bool FLayoutBuilder::IsPreferredEndHop(
	const FDataChainState& Chain, const FDataEdgeState& Edge, const TArray<FAlignmentBlock>& Blocks
) const
{
	const FSegmentState& Hop = Segments[Edge.EndHop];
	return Hop.SourceVertex == Chain.Vertices.Last() && !JoinLaneHeads.Contains(Edge.TargetNode)
		&& Blocks[Vertices[Hop.TargetVertex].AlignmentBlock].Vertices[0] == Hop.TargetVertex;
}

void FLayoutBuilder::CollectEndHopPreferences(const TConstArrayView<int32> Chains, const TArray<FAlignmentBlock>& Blocks)
{
	for (const int32 ChainIndex : Chains)
	{
		FDataChainState& Chain = DataChains[ChainIndex];
		for (const int32 EdgeIndex : Chain.Edges)
		{
			const FDataEdgeState& Edge = DataEdges[EdgeIndex];
			if (IsReaderOnChainSide(Chain, Edge) && IsPreferredEndHop(Chain, Edge, Blocks))
			{
				Chain.EndHopPreference.Add(Edge.EndHop);
			}
		}
	}
}

bool FLayoutBuilder::AnyChainHasCompetingReaders(const TConstArrayView<int32> Chains) const
{
	return Chains.ContainsByPredicate([this](const int32 ChainIndex)
									  { return DataChains[ChainIndex].EndHopPreference.Num() > 1; });
}

FLayoutBuilder::FLayerTrial FLayoutBuilder::SaveLayerTrial(const FComponentState& Component) const
{ return FLayerTrial{ Component.Layers, bReportedContradictoryBranchOrder, Plan.Diagnostics.Num() }; }

void FLayoutBuilder::RestoreLayerTrial(FComponentState& Component, const FLayerTrial& Saved)
{
	Component.Layers = Saved.Layers;
	for (const TArray<int32>& Layer : Component.Layers)
	{
		RenumberLayer(Layer, 0);
	}
	bReportedContradictoryBranchOrder = Saved.bReportedBranchOrder;
	Plan.Diagnostics.SetNum(Saved.DiagnosticCount);
}

void FLayoutBuilder::SortEndHopsByTrialRows(
	FComponentState& Component, TArray<FAlignmentBlock>& Blocks, const TConstArrayView<int32> Chains
)
{
	const FLayerTrial Saved = SaveLayerTrial(Component);
	SplitCyclicDataBlocks(Component, Blocks, EBlockClaims::ExecutionAndDataWithoutEndHops);
	OrderAlignmentBlocks(Component, Blocks);
	PositionAlignmentBlocks(Component, Blocks);
	for (const int32 ChainIndex : Chains)
	{
		SortEndHopsByRowDistance(DataChains[ChainIndex]);
	}
	RestoreLayerTrial(Component, Saved);
}

void FLayoutBuilder::SortEndHopsByRowDistance(FDataChainState& Chain) const
{
	const double Row = Vertices[Chain.Vertices.Last()].Position.Y;
	const auto Distance = [this, Row](const int32 Hop)
	{
		const FSegmentState& Segment = Segments[Hop];
		return FMath::Abs(Vertices[Segment.TargetVertex].Position.Y + Segment.TargetPortY - Row);
	};
	Chain.EndHopPreference.Sort(
		[this, &Distance](const int32 A, const int32 B)
		{
			const double LeftDistance = Distance(A);
			const double RightDistance = Distance(B);
			if (LeftDistance != RightDistance) { return LeftDistance < RightDistance; }
			const FString& LeftKey = Vertices[Segments[A].TargetVertex].StableKey;
			const FString& RightKey = Vertices[Segments[B].TargetVertex].StableKey;
			return StableEqual(LeftKey, RightKey) ? A < B : StableLess(LeftKey, RightKey);
		}
	);
}

void FLayoutBuilder::OrderAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks)
{
	TArray<int32> Ordered = TopologicalBlockOrder(ChooseBlockOrderGraph(Component, Blocks.Num()), Blocks);
	if (Ordered.Num() != Blocks.Num())
	{
		const TArray<int32> Remaining = UnorderedBlocks(Ordered, Blocks);
		Ordered.Append(Remaining);
		ReportContradictoryBranchOrder(Blocks[Remaining[0]]);
	}
	AssignGlobalOrder(Blocks, Ordered);
	SortLayersByBlockOrder(Component, Blocks);
}

FBlockOrderGraph FLayoutBuilder::ChooseBlockOrderGraph(const FComponentState& Component, const int32 BlockCount) const
{
	if (IsPreserveMode()) { return BuildBlockOrderGraph(Component, BlockCount, ELayerOrderConstraints::Drop); }
	FBlockOrderGraph WithLayerOrder = BuildBlockOrderGraph(Component, BlockCount, ELayerOrderConstraints::Keep);
	if (WithLayerOrder.IsAcyclic()) { return WithLayerOrder; }
	return BuildBlockOrderGraph(Component, BlockCount, ELayerOrderConstraints::Drop);
}

FBlockOrderGraph FLayoutBuilder::BuildBlockOrderGraph(
	const FComponentState& Component, const int32 BlockCount, const ELayerOrderConstraints LayerOrderConstraints
) const
{
	FBlockOrderGraph Graph(BlockCount);
	for (const TArray<FOrderConstraint>* Set : { &BranchConstraints, &JoinLaneConstraints })
	{
		for (const FOrderConstraint& Constraint : *Set)
		{
			if (Vertices[Constraint.Before].Component != Nodes[Component.Nodes[0]].Component) { continue; }
			Graph.AddPair(Vertices[Constraint.Before].AlignmentBlock, Vertices[Constraint.After].AlignmentBlock);
		}
	}
	if (LayerOrderConstraints != ELayerOrderConstraints::Keep) { return Graph; }
	for (const TArray<int32>& Layer : Component.Layers)
	{
		for (int32 Order = 1; Order < Layer.Num(); ++Order)
		{
			Graph.AddPair(Vertices[Layer[Order - 1]].AlignmentBlock, Vertices[Layer[Order]].AlignmentBlock);
		}
	}
	return Graph;
}

void FLayoutBuilder::ReportContradictoryBranchOrder(const FAlignmentBlock& FirstUnordered)
{
	if (bReportedContradictoryBranchOrder) { return; }
	bReportedContradictoryBranchOrder = true;
	AddDiagnostic(
		EDiagnosticSeverity::Warning,
		EDiagnosticCode::ContradictoryBranchOrder,
		FirstUnordered.StableKey,
		TEXT("Alignment blocks make branch-output constraints contradictory; stable order broke the cycle.")
	);
}

void FLayoutBuilder::SortLayersByBlockOrder(FComponentState& Component, const TArray<FAlignmentBlock>& Blocks)
{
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
		RenumberLayer(Layer, 0);
	}
}

double FLayoutBuilder::MeasurePureInputCorridor(const int32 NodeIndex, FCorridorWalk& Walk, bool& bHitCycle) const
{
	if (Walk.Visiting.Contains(NodeIndex))
	{
		bHitCycle = true;
		return 0.0;
	}
	if (const double* Cached = Walk.Cache.Find(NodeIndex)) { return *Cached; }
	Walk.Visiting.Add(NodeIndex);
	// WHY: a walk cut short by a cycle depends on the path taken, so only cycle-free subtrees are cached.
	bool bSubtreeHitCycle = false;
	double Width = 0.0;
	const double ProviderGap = IsPreserveMode() ? FMath::Max(Settings.PureNodeHorizontalSpacing, LayoutCell())
												: Settings.PureNodeHorizontalSpacing;
	for (const int32 EdgeIndex : Nodes[NodeIndex].DataIn)
	{
		const int32 ProviderIndex = DataEdges[EdgeIndex].SourceNode;
		const FNodeState& Provider = Nodes[ProviderIndex];
		if (Provider.Component != Nodes[NodeIndex].Component || IsExecutionParticipant(Provider)) { continue; }
		const double Candidate =
			Provider.Snapshot.Size.X + ProviderGap + MeasurePureInputCorridor(ProviderIndex, Walk, bSubtreeHitCycle);
		Width = FMath::Max(Width, Candidate);
	}
	Walk.Visiting.Remove(NodeIndex);
	if (!bSubtreeHitCycle) { Walk.Cache.Add(NodeIndex, Width); }
	bHitCycle |= bSubtreeHitCycle;
	return Width;
}

enum class EReaderChange : uint8
{
	Unchanged,
	Changed,
};

class FLayoutBuilder::FInputStackBuilder
{
public:
	explicit FInputStackBuilder(FLayoutBuilder& InLayout);

	void Build();

private:
	[[nodiscard]]
	bool IsStackedInput(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsExecutionNode(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsKeyLess(int32 A, int32 B) const;
	[[nodiscard]]
	int32 ExecutionOrderOf(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsEarlierExecution(int32 A, int32 B) const;
	[[nodiscard]]
	bool IsCloserReader(int32 Reader, int32 Hops, int32 BestReader, int32 BestHops) const;
	[[nodiscard]]
	int32 SameComponentTarget(int32 NodeIndex, int32 EdgeIndex) const;
	[[nodiscard]]
	int32 PortOrderInto(int32 Source, int32 Target) const;

	void ResetStacks();
	void SeedDirectReaders();
	void SeedDirectReader(int32 NodeIndex);
	void PropagateReaders();
	[[nodiscard]]
	EReaderChange PropagateReadersOnce();
	[[nodiscard]]
	EReaderChange PropagateReaderInto(int32 NodeIndex);

	void AssignChainOwners();
	[[nodiscard]]
	int32 ChainOwnerOf(int32 NodeIndex) const;
	[[nodiscard]]
	int32 NextStackedOnChain(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsOneStepCloserOnChain(int32 NodeIndex, int32 Target) const;
	[[nodiscard]]
	TArray<int32> CollectUnreadInputs() const;
	void AssignUnreadOwners();
	[[nodiscard]]
	int32 UnreadOwnerOf(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsOwnedThrough(int32 Start, int32 NodeIndex) const;

	void MoveSharedInputsToFork();
	[[nodiscard]]
	int32 ForkOwnerOf(int32 NodeIndex) const;
	[[nodiscard]]
	TArray<int32> ExecutionReadersThrough(int32 NodeIndex) const;
	[[nodiscard]]
	TArray<int32> SharedSliceKeyPrefix(const TArray<int32>& Readers) const;
	[[nodiscard]]
	bool IsAnyReaderAt(const TArray<int32>& Readers, const TArray<int32>& Prefix) const;
	[[nodiscard]]
	int32 FirstReaderRank(const TArray<int32>& Readers) const;
	[[nodiscard]]
	int32 LatestForkBefore(int32 Component, const TArray<int32>& Prefix, int32 FirstRank) const;
	[[nodiscard]]
	bool IsLaterFork(int32 Candidate, int32 Best) const;
	void ApplyForkOwners(const TArray<int32>& Fork);
	[[nodiscard]]
	bool IsForkedThroughOwner(int32 NodeIndex, const TArray<int32>& Fork) const;

	void LinkStackChildren();
	void SortStackChildren();
	void SizeStackBlocks();
	[[nodiscard]]
	double StackColumnWidth(const TArray<int32>& Layer);
	void PackLayerStacks(const TArray<int32>& Layer, double ColumnWidth);
	void LayoutLooseStacks();

	FLayoutBuilder& Layout;
	TArray<int32> Earliest;
	TArray<int32> Distance;
};

FLayoutBuilder::FInputStackBuilder::FInputStackBuilder(FLayoutBuilder& InLayout)
	: Layout(InLayout)
{
	Earliest.Init(INDEX_NONE, Layout.Nodes.Num());
	Distance.Init(MAX_int32, Layout.Nodes.Num());
}

void FLayoutBuilder::FInputStackBuilder::Build()
{
	ResetStacks();
	SeedDirectReaders();
	PropagateReaders();
	AssignChainOwners();
	AssignUnreadOwners();
	if (Layout.UsesDocumentRule(EDocumentRule::SharedInputsAtFork) && Layout.UsesBranchSlices())
	{
		MoveSharedInputsToFork();
	}
	LinkStackChildren();
	SortStackChildren();
	SizeStackBlocks();
	LayoutLooseStacks();
}

bool FLayoutBuilder::FInputStackBuilder::IsStackedInput(const int32 NodeIndex) const
{
	const FNodeState& Node = Layout.Nodes[NodeIndex];
	return Node.Snapshot.bIsPure && !Layout.IsExecutionParticipant(Node);
}

bool FLayoutBuilder::FInputStackBuilder::IsExecutionNode(const int32 NodeIndex) const
{ return Layout.IsExecutionParticipant(Layout.Nodes[NodeIndex]); }

bool FLayoutBuilder::FInputStackBuilder::IsKeyLess(const int32 A, const int32 B) const
{ return StableLess(Layout.Nodes[A].Snapshot.Key.Value, Layout.Nodes[B].Snapshot.Key.Value); }

int32 FLayoutBuilder::FInputStackBuilder::ExecutionOrderOf(const int32 NodeIndex) const
{
	const int32 Vertex = Layout.Nodes[NodeIndex].Vertex;
	return Vertex != INDEX_NONE ? Layout.Vertices[Vertex].Order : MAX_int32;
}

bool FLayoutBuilder::FInputStackBuilder::IsEarlierExecution(const int32 A, const int32 B) const
{
	const int32 RankA = Layout.Nodes[A].Rank;
	const int32 RankB = Layout.Nodes[B].Rank;
	if (RankA != RankB) { return RankA < RankB; }
	const int32 OrderA = ExecutionOrderOf(A);
	const int32 OrderB = ExecutionOrderOf(B);
	if (OrderA != OrderB) { return OrderA < OrderB; }
	return IsKeyLess(A, B);
}

bool FLayoutBuilder::FInputStackBuilder::IsCloserReader(
	const int32 Reader, const int32 Hops, const int32 BestReader, const int32 BestHops
) const
{
	if (BestReader == INDEX_NONE) { return true; }
	if (Reader != BestReader) { return IsEarlierExecution(Reader, BestReader); }
	return Hops < BestHops;
}

int32 FLayoutBuilder::FInputStackBuilder::SameComponentTarget(const int32 NodeIndex, const int32 EdgeIndex) const
{
	const int32 Target = Layout.DataEdges[EdgeIndex].TargetNode;
	const bool bSameComponent = Layout.Nodes[Target].Component == Layout.Nodes[NodeIndex].Component;
	return Target != NodeIndex && bSameComponent ? Target : INDEX_NONE;
}

int32 FLayoutBuilder::FInputStackBuilder::PortOrderInto(const int32 Source, const int32 Target) const
{
	int32 Order = MAX_int32;
	for (const int32 EdgeIndex : Layout.Nodes[Source].DataOut)
	{
		const FDataEdgeState& Edge = Layout.DataEdges[EdgeIndex];
		if (Edge.TargetNode == Target)
		{
			Order = FMath::Min(Order, Layout.GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.SemanticOrder);
		}
	}
	return Order;
}

void FLayoutBuilder::FInputStackBuilder::ResetStacks()
{
	for (FNodeState& Node : Layout.Nodes)
	{
		Node.StackOwner = INDEX_NONE;
		Node.StackChildren.Reset();
	}
}

void FLayoutBuilder::FInputStackBuilder::SeedDirectReaders()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex)) { SeedDirectReader(NodeIndex); }
	}
}

void FLayoutBuilder::FInputStackBuilder::SeedDirectReader(const int32 NodeIndex)
{
	for (const int32 EdgeIndex : Layout.Nodes[NodeIndex].DataOut)
	{
		const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
		if (Target == INDEX_NONE || !IsExecutionNode(Target)) { continue; }
		if (!IsCloserReader(Target, 1, Earliest[NodeIndex], Distance[NodeIndex])) { continue; }
		Earliest[NodeIndex] = Target;
		Distance[NodeIndex] = 1;
	}
}

void FLayoutBuilder::FInputStackBuilder::PropagateReaders()
{
	EReaderChange Change = EReaderChange::Changed;
	while (Change == EReaderChange::Changed)
	{
		Change = PropagateReadersOnce();
	}
}

EReaderChange FLayoutBuilder::FInputStackBuilder::PropagateReadersOnce()
{
	EReaderChange Change = EReaderChange::Unchanged;
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex) && PropagateReaderInto(NodeIndex) == EReaderChange::Changed)
		{
			Change = EReaderChange::Changed;
		}
	}
	return Change;
}

EReaderChange FLayoutBuilder::FInputStackBuilder::PropagateReaderInto(const int32 NodeIndex)
{
	EReaderChange Change = EReaderChange::Unchanged;
	for (const int32 EdgeIndex : Layout.Nodes[NodeIndex].DataOut)
	{
		const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
		if (Target == INDEX_NONE || !IsStackedInput(Target) || Earliest[Target] == INDEX_NONE) { continue; }
		const int32 Hops = Distance[Target] + 1;
		if (!IsCloserReader(Earliest[Target], Hops, Earliest[NodeIndex], Distance[NodeIndex])) { continue; }
		Earliest[NodeIndex] = Earliest[Target];
		Distance[NodeIndex] = Hops;
		Change = EReaderChange::Changed;
	}
	return Change;
}

void FLayoutBuilder::FInputStackBuilder::AssignChainOwners()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex) && Earliest[NodeIndex] != INDEX_NONE)
		{
			Layout.Nodes[NodeIndex].StackOwner = ChainOwnerOf(NodeIndex);
		}
	}
}

int32 FLayoutBuilder::FInputStackBuilder::ChainOwnerOf(const int32 NodeIndex) const
{ return Distance[NodeIndex] == 1 ? Earliest[NodeIndex] : NextStackedOnChain(NodeIndex); }

int32 FLayoutBuilder::FInputStackBuilder::NextStackedOnChain(const int32 NodeIndex) const
{
	int32 Best = INDEX_NONE;
	int32 BestPort = MAX_int32;
	for (const int32 EdgeIndex : Layout.Nodes[NodeIndex].DataOut)
	{
		const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
		if (Target == INDEX_NONE || !IsOneStepCloserOnChain(NodeIndex, Target)) { continue; }
		const int32 Port = PortOrderInto(NodeIndex, Target);
		if (Best == INDEX_NONE || Port < BestPort || (Port == BestPort && IsKeyLess(Target, Best)))
		{
			Best = Target;
			BestPort = Port;
		}
	}
	return Best;
}

bool FLayoutBuilder::FInputStackBuilder::IsOneStepCloserOnChain(const int32 NodeIndex, const int32 Target) const
{
	return IsStackedInput(Target) && Earliest[Target] == Earliest[NodeIndex] && Distance[Target] == Distance[NodeIndex] - 1;
}

TArray<int32> FLayoutBuilder::FInputStackBuilder::CollectUnreadInputs() const
{
	TArray<int32> Unread;
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex) && Earliest[NodeIndex] == INDEX_NONE) { Unread.Add(NodeIndex); }
	}
	Unread.Sort([this](const int32 A, const int32 B) { return IsKeyLess(A, B); });
	return Unread;
}

void FLayoutBuilder::FInputStackBuilder::AssignUnreadOwners()
{
	for (const int32 NodeIndex : CollectUnreadInputs())
	{
		Layout.Nodes[NodeIndex].StackOwner = UnreadOwnerOf(NodeIndex);
	}
}

int32 FLayoutBuilder::FInputStackBuilder::UnreadOwnerOf(const int32 NodeIndex) const
{
	int32 Best = INDEX_NONE;
	for (const int32 EdgeIndex : Layout.Nodes[NodeIndex].DataOut)
	{
		const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
		if (Target == INDEX_NONE || !IsStackedInput(Target) || IsOwnedThrough(Target, NodeIndex)) { continue; }
		if (Best == INDEX_NONE || IsKeyLess(Target, Best)) { Best = Target; }
	}
	return Best;
}

bool FLayoutBuilder::FInputStackBuilder::IsOwnedThrough(const int32 Start, const int32 NodeIndex) const
{
	int32 Current = Start;
	for (int32 Step = 0; Current != INDEX_NONE && Step < Layout.Nodes.Num(); ++Step)
	{
		if (Current == NodeIndex) { return true; }
		Current = Layout.Nodes[Current].StackOwner;
	}
	return false;
}

void FLayoutBuilder::FInputStackBuilder::MoveSharedInputsToFork()
{
	TArray<int32> Fork;
	Fork.Init(INDEX_NONE, Layout.Nodes.Num());
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		Fork[NodeIndex] = ForkOwnerOf(NodeIndex);
	}
	ApplyForkOwners(Fork);
}

int32 FLayoutBuilder::FInputStackBuilder::ForkOwnerOf(const int32 NodeIndex) const
{
	if (!IsStackedInput(NodeIndex) || Earliest[NodeIndex] == INDEX_NONE) { return INDEX_NONE; }
	const TArray<int32> Readers = ExecutionReadersThrough(NodeIndex);
	if (Readers.Num() < 2) { return INDEX_NONE; }
	const TArray<int32> Prefix = SharedSliceKeyPrefix(Readers);
	if (Prefix.IsEmpty() || IsAnyReaderAt(Readers, Prefix)) { return INDEX_NONE; }
	return LatestForkBefore(Layout.Nodes[NodeIndex].Component, Prefix, FirstReaderRank(Readers));
}

TArray<int32> FLayoutBuilder::FInputStackBuilder::ExecutionReadersThrough(const int32 NodeIndex) const
{
	TArray<int32> Readers;
	TArray<int32> Pending{ NodeIndex };
	TSet<int32> Seen{ NodeIndex };
	while (!Pending.IsEmpty())
	{
		const int32 Current = Pending.Pop(EAllowShrinking::No);
		for (const int32 EdgeIndex : Layout.Nodes[Current].DataOut)
		{
			const int32 Target = SameComponentTarget(Current, EdgeIndex);
			if (Target == INDEX_NONE || Seen.Contains(Target)) { continue; }
			Seen.Add(Target);
			if (IsExecutionNode(Target)) { Readers.Add(Target); }
			else if (IsStackedInput(Target)) { Pending.Add(Target); }
		}
	}
	return Readers;
}

TArray<int32> FLayoutBuilder::FInputStackBuilder::SharedSliceKeyPrefix(const TArray<int32>& Readers) const
{
	TArray<int32> Prefix = Layout.Nodes[Readers[0]].SliceKey;
	for (const int32 Reader : Readers)
	{
		Prefix.SetNum(SharedPrefixLength(Prefix, Layout.Nodes[Reader].SliceKey));
	}
	return Prefix;
}

bool FLayoutBuilder::FInputStackBuilder::IsAnyReaderAt(const TArray<int32>& Readers, const TArray<int32>& Prefix) const
{
	return Readers.ContainsByPredicate([this, &Prefix](const int32 Reader)
									   { return Layout.Nodes[Reader].SliceKey == Prefix; });
}

int32 FLayoutBuilder::FInputStackBuilder::FirstReaderRank(const TArray<int32>& Readers) const
{
	int32 FirstRank = MAX_int32;
	for (const int32 Reader : Readers)
	{
		FirstRank = FMath::Min(FirstRank, Layout.Nodes[Reader].Rank);
	}
	return FirstRank;
}

int32 FLayoutBuilder::FInputStackBuilder::LatestForkBefore(
	const int32 Component, const TArray<int32>& Prefix, const int32 FirstRank
) const
{
	int32 Best = INDEX_NONE;
	for (const int32 Candidate : Layout.Components[Component].Nodes)
	{
		const FNodeState& Node = Layout.Nodes[Candidate];
		if (!Layout.IsExecutionParticipant(Node) || Node.SliceKey != Prefix || Node.Rank >= FirstRank) { continue; }
		if (Best == INDEX_NONE || IsLaterFork(Candidate, Best)) { Best = Candidate; }
	}
	return Best;
}

bool FLayoutBuilder::FInputStackBuilder::IsLaterFork(const int32 Candidate, const int32 Best) const
{
	const int32 CandidateRank = Layout.Nodes[Candidate].Rank;
	const int32 BestRank = Layout.Nodes[Best].Rank;
	return CandidateRank > BestRank || (CandidateRank == BestRank && IsKeyLess(Candidate, Best));
}

void FLayoutBuilder::FInputStackBuilder::ApplyForkOwners(const TArray<int32>& Fork)
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (Fork[NodeIndex] != INDEX_NONE && !IsForkedThroughOwner(NodeIndex, Fork))
		{
			Layout.Nodes[NodeIndex].StackOwner = Fork[NodeIndex];
		}
	}
}

bool FLayoutBuilder::FInputStackBuilder::IsForkedThroughOwner(const int32 NodeIndex, const TArray<int32>& Fork) const
{
	const int32 Owner = Layout.Nodes[NodeIndex].StackOwner;
	return Owner != INDEX_NONE && !IsExecutionNode(Owner) && Fork[Owner] != INDEX_NONE;
}

void FLayoutBuilder::FInputStackBuilder::LinkStackChildren()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		const int32 Owner = Layout.Nodes[NodeIndex].StackOwner;
		if (Owner != INDEX_NONE) { Layout.Nodes[Owner].StackChildren.Add(NodeIndex); }
	}
}

void FLayoutBuilder::FInputStackBuilder::SortStackChildren()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		Layout.Nodes[NodeIndex].StackChildren.Sort(
			[this, NodeIndex](const int32 A, const int32 B)
			{
				const int32 Left = PortOrderInto(A, NodeIndex);
				const int32 Right = PortOrderInto(B, NodeIndex);
				return Left != Right ? Left < Right : IsKeyLess(A, B);
			}
		);
	}
}

void FLayoutBuilder::FInputStackBuilder::SizeStackBlocks()
{
	for (const FComponentState& Component : Layout.Components)
	{
		for (const TArray<int32>& Layer : Component.Layers)
		{
			PackLayerStacks(Layer, StackColumnWidth(Layer));
		}
	}
}

double FLayoutBuilder::FInputStackBuilder::StackColumnWidth(const TArray<int32>& Layer)
{
	double ColumnWidth = 0.0;
	for (const int32 VertexIndex : Layer)
	{
		const FVertexState& Vertex = Layout.Vertices[VertexIndex];
		ColumnWidth = FMath::Max(ColumnWidth, Vertex.Size.X);
		if (Vertex.bVirtual) { continue; }
		for (const int32 Child : Layout.Nodes[Vertex.Node].StackChildren)
		{
			ColumnWidth = FMath::Max(ColumnWidth, Layout.LayoutStackNaturally(Child).X);
		}
	}
	return ColumnWidth;
}

void FLayoutBuilder::FInputStackBuilder::PackLayerStacks(const TArray<int32>& Layer, const double ColumnWidth)
{
	for (const int32 VertexIndex : Layer)
	{
		FVertexState& Vertex = Layout.Vertices[VertexIndex];
		if (Vertex.bVirtual || Layout.Nodes[Vertex.Node].StackChildren.IsEmpty()) { continue; }
		const FVector2D Block = Layout.PackStackChildren(Vertex.Node, ColumnWidth);
		FNodeState& Node = Layout.Nodes[Vertex.Node];
		Node.StackBlock = Block;
		Vertex.Above = Node.StackAbove;
		Vertex.Size = FVector2D{ Block.X, Block.Y - Vertex.Above };
	}
}

void FLayoutBuilder::FInputStackBuilder::LayoutLooseStacks()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex) && Layout.Nodes[NodeIndex].StackOwner == INDEX_NONE)
		{
			(void)Layout.LayoutStackNaturally(NodeIndex);
		}
	}
}

void FLayoutBuilder::BuildInputStacks()
{
	if (!UsesInputStacks()) { return; }
	FInputStackBuilder(*this).Build();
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
	const int32 Owner = Nodes[NodeIndex].StackOwner;
	if (Owner == INDEX_NONE) { return false; }
	return Nodes[Owner].StackOwner == INDEX_NONE ? FeedsSelfTarget(NodeIndex, Owner) : StacksAbove(Owner);
}

FVector2D FLayoutBuilder::PackStackChildren(const int32 NodeIndex, const double RowWidth)
{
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
			if (X > 0.0 && X + ChildWidth > RowWidth + UE_DOUBLE_KINDA_SMALL_NUMBER)
			{
				FlushRow();
				X = 0.0;
			}
			Row.Add(Child);
			X = SnapUp(X + ChildWidth + Microgrid, Microgrid);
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
	FCorridorWalk CorridorWalk;
	RankWidths.Init(0.0, Component.Layers.Num());
	RankInputCorridors.Init(0.0, Component.Layers.Num());
	AuthoredRankPositions.SetNum(Component.Layers.Num());
	for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
	{
		for (const int32 VertexIndex : Component.Layers[Rank])
		{
			const FVertexState& Vertex = Vertices[VertexIndex];
			RankWidths[Rank] = FMath::Max(RankWidths[Rank], Vertex.Size.X);
			if (IsPreserveMode())
			{
				if (!Vertex.bVirtual)
				{
					bool bHitCycle = false;
					RankInputCorridors[Rank] =
						FMath::Max(RankInputCorridors[Rank], MeasurePureInputCorridor(Vertex.Node, CorridorWalk, bHitCycle));
				}
				if (Component.bHasAuthoredAnchor && Vertex.bHasOriginalPosition)
				{
					AuthoredRankPositions[Rank].Add(Vertex.OriginalPosition.X);
				}
			}
		}
	}
	double X = 0.0;
	const double ColumnGrid = ColumnSnapGrid();
	const double MinimumGap = FMath::Max(Settings.HorizontalSpacing, LayoutCell());
	for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
	{
		if (Rank > 0)
		{
			double ColumnDelta = RankWidths[Rank - 1] + MinimumGap + RankInputCorridors[Rank];
			if (IsPreserveMode() && !AuthoredRankPositions[Rank - 1].IsEmpty() && !AuthoredRankPositions[Rank].IsEmpty())
			{
				const double AuthoredDelta = Median(AuthoredRankPositions[Rank]) - Median(AuthoredRankPositions[Rank - 1]);
				ColumnDelta = FMath::Max(ColumnDelta, SnapUp(AuthoredDelta, ColumnGrid));
			}
			X = SnapUp(X + ColumnDelta, ColumnGrid);
		}
		for (const int32 VertexIndex : Component.Layers[Rank])
		{
			Vertices[VertexIndex].Position.X = X;
		}
	}
}

[[nodiscard]]
TArray<int32> BlocksInGlobalOrder(const TArray<FAlignmentBlock>& Blocks)
{
	TArray<int32> BlocksByOrder;
	for (int32 BlockIndex = 0; BlockIndex < Blocks.Num(); ++BlockIndex)
	{
		BlocksByOrder.Add(BlockIndex);
	}
	BlocksByOrder.Sort([&Blocks](const int32 A, const int32 B) { return Blocks[A].GlobalOrder < Blocks[B].GlobalOrder; });
	return BlocksByOrder;
}

void FLayoutBuilder::PositionAlignmentBlocks(FComponentState& Component, TArray<FAlignmentBlock>& Blocks)
{
	const FBlockStacking Stacking{
		Component,
		Blocks,
		FMath::Max(Settings.VerticalSpacing, Settings.CollisionClearance),
		UsesDataVirtualChains() ? Settings.DataLaneRowSpacing : 0.0,
	};
	for (const int32 BlockIndex : BlocksInGlobalOrder(Blocks))
	{
		PositionAlignmentBlock(Stacking, BlockIndex);
	}
}

void FLayoutBuilder::PositionAlignmentBlock(const FBlockStacking& Stacking, const int32 BlockIndex)
{
	FAlignmentBlock& Block = Stacking.Blocks[BlockIndex];
	FBlockFloor Floor{ BlockIndex, AuthoredBlockBase(Stacking.Component, Block) };
	for (const int32 VertexIndex : Block.Vertices)
	{
		RaiseFloorForVertex(Stacking, VertexIndex, Floor);
	}
	Block.BaseY = SnapBlockBase(Block, Floor.BaseY, Stacking.LaneRowSpacing);
	PlaceBlockVertices(Block);
}

double FLayoutBuilder::AuthoredBlockBase(const FComponentState& Component, const FAlignmentBlock& Block) const
{
	if (!IsPreserveMode() || !Component.bHasAuthoredAnchor) { return 0.0; }
	TArray<double> AuthoredBases;
	for (const int32 VertexIndex : Block.Vertices)
	{
		const FVertexState& Vertex = Vertices[VertexIndex];
		if (!Vertex.bHasOriginalPosition) { continue; }
		AuthoredBases.Add(Vertex.OriginalPosition.Y - Component.AuthoredAnchor.Y - Vertex.RelativeY);
	}
	return AuthoredBases.IsEmpty() ? 0.0 : Median(MoveTemp(AuthoredBases));
}

void FLayoutBuilder::RaiseFloorForVertex(const FBlockStacking& Stacking, const int32 VertexIndex, FBlockFloor& Floor) const
{
	const FVertexState& Vertex = Vertices[VertexIndex];
	if (!IsPreserveMode()) { Floor.BaseY = FMath::Max(Floor.BaseY, Vertex.Above - Vertex.RelativeY); }
	if (Vertex.Order == 0) { return; }
	const int32 PreviousVertex = Stacking.Component.Layers[Vertex.Rank][Vertex.Order - 1];
	if (Vertices[PreviousVertex].AlignmentBlock == Floor.BlockIndex) { return; }
	Floor.BaseY = FMath::Max(Floor.BaseY, FloorBelowNeighbour(Stacking, VertexIndex, PreviousVertex));
	RaiseFloorForBranchConstraints(Stacking, VertexIndex, Floor);
}

double FLayoutBuilder::FloorBelowNeighbour(const FBlockStacking& Stacking, const int32 VertexIndex, const int32 PreviousVertex) const
{
	const FVertexState& Vertex = Vertices[VertexIndex];
	const FVertexState& Previous = Vertices[PreviousVertex];
	const double PreviousBottom = Stacking.Blocks[Previous.AlignmentBlock].BaseY + Previous.RelativeY + Previous.Size.Y;
	const bool bDataLanePair = Stacking.LaneRowSpacing > 0.0 && Vertex.bData && Previous.bData;
	const double Gap = bDataLanePair ? Stacking.LaneRowSpacing : Stacking.Clearance;
	return PreviousBottom + Gap + Vertex.Above - Vertex.RelativeY;
}

void FLayoutBuilder::RaiseFloorForBranchConstraints(const FBlockStacking& Stacking, const int32 VertexIndex, FBlockFloor& Floor) const
{
	const int32 GlobalOrder = Stacking.Blocks[Floor.BlockIndex].GlobalOrder;
	for (const FOrderConstraint& Constraint : BranchConstraints)
	{
		if (Constraint.After != VertexIndex) { continue; }
		const int32 BeforeBlockIndex = Vertices[Constraint.Before].AlignmentBlock;
		const bool bEarlierBlock = BeforeBlockIndex != Floor.BlockIndex
								&& Stacking.Blocks[BeforeBlockIndex].GlobalOrder < GlobalOrder;
		if (!bEarlierBlock) { continue; }
		Floor.BaseY = FMath::Max(Floor.BaseY, FloorBelowBranch(Stacking, VertexIndex, Constraint.Before));
	}
}

double FLayoutBuilder::FloorBelowBranch(const FBlockStacking& Stacking, const int32 VertexIndex, const int32 BeforeVertex) const
{
	const FVertexState& Vertex = Vertices[VertexIndex];
	const FVertexState& Before = Vertices[BeforeVertex];
	const double BeforeBottom = Stacking.Blocks[Before.AlignmentBlock].BaseY + Before.RelativeY + Before.Size.Y;
	return BeforeBottom + Stacking.Clearance + Settings.BranchSpacing + Vertex.Above - Vertex.RelativeY;
}

double FLayoutBuilder::SnapBlockBase(const FAlignmentBlock& Block, const double BaseY, const double LaneRowSpacing) const
{
	const bool bAllData =
		!Block.Vertices.ContainsByPredicate([this](const int32 VertexIndex) { return !Vertices[VertexIndex].bData; });
	const bool bLaneRow = LaneRowSpacing > 0.0 && bAllData;
	const double BlockGrid = bLaneRow ? GridY() : LayoutCell();
	return IsGridEnabled() ? SnapUp(BaseY, BlockGrid) : BaseY;
}

void FLayoutBuilder::PlaceBlockVertices(const FAlignmentBlock& Block)
{
	for (const int32 VertexIndex : Block.Vertices)
	{
		FVertexState& Vertex = Vertices[VertexIndex];
		double Y = Block.BaseY + Vertex.RelativeY;
		if (!IsHybridGrid() && IsGridEnabled()) { Y = SnapUp(Y, GridY()); }
		Vertex.Position.Y = Y;
		if (Vertex.bVirtual) { continue; }
		FNodeState& Node = Nodes[Vertex.Node];
		Node.Position = Vertex.Position;
		Node.Order = Vertex.Order;
		Node.bPlaced = true;
	}
}

void FLayoutBuilder::PlaceExecutionLayers()
{
	Plan.Statistics.FinalExecutionCrossings = 0;
	for (FComponentState& Component : Components)
	{
		if (Component.Layers.IsEmpty()) { continue; }
		if (UsesDataVirtualChains())
		{
			OrderDataDummies(Component);
			ChooseDataReaders(Component);
		}
		const TArray<TArray<int32>> CrossingOptimizedLayers = Component.Layers;
		const int64 CrossingOptimizedCount = CountCrossings(Component);
		TArray<FAlignmentBlock> Blocks = SelectAlignmentBlocks(Component, EBlockClaims::ExecutionAndData);
		if (UsesDataVirtualChains()) { SplitCyclicDataBlocks(Component, Blocks, EBlockClaims::ExecutionAndData); }
		OrderAlignmentBlocks(Component, Blocks);
		if (!IsPreserveMode() && CountCrossings(Component) > CrossingOptimizedCount)
		{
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

namespace
{
class FDirectionalProviderSearch
{
public:
	FDirectionalProviderSearch(const FVector2D& InSize, const double InX, const EProviderSide InSide, const TOptional<double> InGrid)
		: Size(InSize)
		, X(InX)
		, Side(InSide)
		, Grid(InGrid)
	{
	}

	[[nodiscard]]
	double Snap(const double Y) const
	{
		if (!Grid.IsSet()) { return Y; }
		return IsAbove() ? SnapDown(Y, *Grid) : SnapUp(Y, *Grid);
	}

	[[nodiscard]]
	TArray<double> CandidateRows(const double Start, const TArray<FRect>& Obstacles) const
	{
		TArray<double> Candidates{ Start };
		for (const FRect& Obstacle : Obstacles)
		{
			if (!OverlapsColumn(Obstacle)) { continue; }
			const double Snapped = Snap(SlotBeside(Obstacle));
			if (IsNotPast(Snapped, Start)) { Candidates.Add(Snapped); }
		}
		Candidates.Sort([this](const double A, const double B) { return IsAbove() ? A > B : A < B; });
		return Candidates;
	}

	[[nodiscard]]
	bool CollidesAt(const double Y, const TArray<FRect>& Obstacles) const
	{
		const FRect Candidate{ X, Y, X + Size.X, Y + Size.Y };
		return Obstacles.ContainsByPredicate([&Candidate](const FRect& Obstacle)
											 { return RectsOverlap(Candidate, Obstacle); });
	}

	[[nodiscard]]
	double BeyondAll(const double Start, const TArray<FRect>& Obstacles) const
	{
		double Extreme = Start;
		for (const FRect& Obstacle : Obstacles)
		{
			if (IsOutsideColumn(Obstacle)) { continue; }
			Extreme = IsAbove() ? FMath::Min(Extreme, SlotBeside(Obstacle)) : FMath::Max(Extreme, SlotBeside(Obstacle));
		}
		return Extreme;
	}

private:
	[[nodiscard]]
	bool IsAbove() const
	{ return Side == EProviderSide::Above; }

	[[nodiscard]]
	bool OverlapsColumn(const FRect& Obstacle) const
	{ return X < Obstacle.Right && X + Size.X > Obstacle.Left; }

	[[nodiscard]]
	bool IsOutsideColumn(const FRect& Obstacle) const
	{ return X >= Obstacle.Right || X + Size.X <= Obstacle.Left; }

	[[nodiscard]]
	double SlotBeside(const FRect& Obstacle) const
	{ return IsAbove() ? Obstacle.Top - Size.Y : Obstacle.Bottom; }

	[[nodiscard]]
	bool IsNotPast(const double Candidate, const double Start) const
	{ return IsAbove() ? Candidate <= Start : Candidate >= Start; }

	FVector2D Size;
	double X = 0.0;
	EProviderSide Side = EProviderSide::Above;
	TOptional<double> Grid;
};
} // namespace

double FLayoutBuilder::FindCollisionFreeProviderY(
	const FNodeState& Node, const double X, const double DesiredY, const EProviderSide ProviderSide, const TArray<FRect>& Obstacles
) const
{
	const FDirectionalProviderSearch Search(Node.Snapshot.Size, X, ProviderSide, PlacementSnapGrid());
	const double Start = Search.Snap(DesiredY);
	for (const double Candidate : Search.CandidateRows(Start, Obstacles))
	{
		if (!Search.CollidesAt(Candidate, Obstacles)) { return Candidate; }
	}
	return Search.Snap(Search.BeyondAll(Start, Obstacles));
}

TOptional<double> FLayoutBuilder::PlacementSnapGrid() const
{
	if (!IsGridEnabled()) { return {}; }
	return LayoutCell();
}

void FLayoutBuilder::PlacePureNode(const FPureWaveCandidate& Candidate, const double ProviderColumnWidth, TArray<FRect>& Obstacles)
{
	FNodeState& Node = Nodes[Candidate.Node];
	const double PositionX = ProviderX(Node, Candidate, ProviderColumnWidth);
	const double DesiredY = ProviderDesiredY(Node, Candidate);
	const double PositionY = FindCollisionFreeProviderY(Node, PositionX, DesiredY, Candidate.ProviderSide, Obstacles);
	Node.Position = FVector2D{ PositionX, PositionY };
	Node.ProviderAnchor = Candidate.PrimaryTarget;
	Node.bPlaced = true;
	Obstacles.Add(MakeNodeObstacle(Node, Settings.CollisionClearance, PureVerticalClearance()));
}

double FLayoutBuilder::ProviderX(const FNodeState& Node, const FPureWaveCandidate& Candidate, const double ProviderColumnWidth) const
{
	const double Unsnapped = UnsnappedProviderX(Node, Candidate, ProviderColumnWidth);
	const double DesiredX = IsGridEnabled() ? SnapDown(Unsnapped, LayoutCell()) : Unsnapped;
	const TOptional<double> MinimumX = RightOfPlacedExecutionSources(Node);
	return MinimumX.IsSet() ? SnapUp(FMath::Max(DesiredX, *MinimumX), ColumnSnapGrid()) : DesiredX;
}

double FLayoutBuilder::UnsnappedProviderX(
	const FNodeState& Node, const FPureWaveCandidate& Candidate, const double ProviderColumnWidth
) const
{
	if (Candidate.PrimaryTarget == INDEX_NONE) { return ReaderAlignedProviderX(Node, Candidate.Targets).Get(0.0); }
	const double ProviderGap = FMath::Max(Settings.PureNodeHorizontalSpacing, LayoutCell());
	return Nodes[Candidate.PrimaryTarget].Position.X - ProviderGap - ProviderColumnWidth;
}

TOptional<double> FLayoutBuilder::ReaderAlignedProviderX(const FNodeState& Node, const TArray<int32>& PlacedTargets) const
{
	TOptional<double> DesiredX;
	for (const int32 EdgeIndex : Node.DataOut)
	{
		const FDataEdgeState& Edge = DataEdges[EdgeIndex];
		if (!PlacedTargets.Contains(Edge.TargetNode)) { continue; }
		const double CandidateX = Nodes[Edge.TargetNode].Position.X - Settings.PureNodeHorizontalSpacing
								- Node.Snapshot.Size.X;
		DesiredX = DesiredX.IsSet() ? FMath::Min(*DesiredX, CandidateX) : CandidateX;
	}
	return DesiredX;
}

TOptional<double> FLayoutBuilder::RightOfPlacedExecutionSources(const FNodeState& Node) const
{
	TOptional<double> MinimumX;
	for (const int32 EdgeIndex : Node.DataIn)
	{
		const FNodeState& Source = Nodes[DataEdges[EdgeIndex].SourceNode];
		if (!Source.bPlaced || !IsExecutionParticipant(Source)) { continue; }
		const double CandidateX = Source.Position.X + Source.Snapshot.Size.X + LayoutCell();
		MinimumX = MinimumX.IsSet() ? FMath::Max(*MinimumX, CandidateX) : CandidateX;
	}
	return MinimumX;
}

double FLayoutBuilder::ProviderDesiredY(const FNodeState& Node, const FPureWaveCandidate& Candidate) const
{
	if (Candidate.PrimaryTarget == INDEX_NONE) { return Median(ReaderPinAlignedYs(Node, Candidate.Targets)); }
	const FNodeState& Target = Nodes[Candidate.PrimaryTarget];
	const double VerticalGap = FMath::Max(Settings.PureNodeVerticalSpacing, LayoutCell());
	return Candidate.ProviderSide == EProviderSide::Above ? Target.Position.Y - VerticalGap - Node.Snapshot.Size.Y
														  : Target.Position.Y + Target.Snapshot.Size.Y + VerticalGap;
}

TArray<double> FLayoutBuilder::ReaderPinAlignedYs(const FNodeState& Node, const TArray<int32>& PlacedTargets) const
{
	TArray<double> PinYs;
	for (const int32 EdgeIndex : Node.DataOut)
	{
		const FDataEdgeState& Edge = DataEdges[EdgeIndex];
		if (!PlacedTargets.Contains(Edge.TargetNode)) { continue; }
		const double TargetPinY = Nodes[Edge.TargetNode].Position.Y
								+ GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.Offset.Y;
		PinYs.Add(TargetPinY - GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.Offset.Y);
	}
	return PinYs;
}

void FLayoutBuilder::PlacePureWave(FComponentState& Component, TArray<int32>& RemainingPureNodes)
{
	TArray<FPureWaveCandidate> Candidates;
	for (const int32 NodeIndex : RemainingPureNodes)
	{
		if (TOptional<FPureWaveCandidate> Candidate = PureWaveCandidate(NodeIndex))
		{
			Candidates.Add(MoveTemp(*Candidate));
		}
	}
	Candidates.Sort([this](const FPureWaveCandidate& A, const FPureWaveCandidate& B)
					{ return PureWaveCandidateLess(A, B); });
	const TMap<int64, double> ColumnWidths = ProviderColumnWidths(Candidates);
	TArray<FRect> Obstacles = PlacedNodeObstacles(Component);
	TSet<int32> PlacedThisWave;
	for (const FPureWaveCandidate& Candidate : Candidates)
	{
		PlacePureNode(Candidate, ColumnWidths.FindChecked(Candidate.ProviderColumnKey), Obstacles);
		PlacedThisWave.Add(Candidate.Node);
	}
	RemainingPureNodes.RemoveAll([&PlacedThisWave](const int32 NodeIndex) { return PlacedThisWave.Contains(NodeIndex); });
}

TOptional<FPureWaveCandidate> FLayoutBuilder::PureWaveCandidate(const int32 NodeIndex) const
{
	FPureWaveCandidate Candidate = PlacedReadersOf(NodeIndex);
	if (Candidate.Targets.IsEmpty()) { return {}; }
	Candidate.Targets.Sort([this](const int32 A, const int32 B) { return ReadingNodeLess(A, B); });
	const FNodeState& PrimaryTarget = Nodes[Candidate.PrimaryTarget];
	Candidate.ProviderSide = PureProviderSide(Nodes[NodeIndex], PrimaryTarget, Candidate.TargetPortOrder);
	Candidate.ProviderColumnKey = FMath::RoundToInt64(PrimaryTarget.Position.X / FMath::Max(1.0, LayoutCell()));
	return Candidate;
}

FPureWaveCandidate FLayoutBuilder::PlacedReadersOf(const int32 NodeIndex) const
{
	FPureWaveCandidate Candidate;
	Candidate.Node = NodeIndex;
	for (const int32 EdgeIndex : Nodes[NodeIndex].DataOut)
	{
		const FDataEdgeState& Edge = DataEdges[EdgeIndex];
		const FNodeState& Reader = Nodes[Edge.TargetNode];
		if (!Reader.bPlaced || Reader.Component != Nodes[NodeIndex].Component) { continue; }
		Candidate.Targets.AddUnique(Edge.TargetNode);
		const int32 PortOrder = GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.SemanticOrder;
		if (IsPreferredPrimaryTarget(Candidate, Edge.TargetNode, PortOrder))
		{
			Candidate.PrimaryTarget = Edge.TargetNode;
			Candidate.TargetPortOrder = PortOrder;
		}
	}
	return Candidate;
}

bool FLayoutBuilder::IsPreferredPrimaryTarget(const FPureWaveCandidate& Candidate, const int32 Target, const int32 PortOrder) const
{
	if (Candidate.PrimaryTarget == INDEX_NONE || PortOrder < Candidate.TargetPortOrder) { return true; }
	return PortOrder == Candidate.TargetPortOrder && ReadingNodeLess(Target, Candidate.PrimaryTarget);
}

EProviderSide FLayoutBuilder::PureProviderSide(
	const FNodeState& Provider, const FNodeState& PrimaryTarget, const int32 TargetPortOrder
) const
{
	if (UsesAuthoredPositions(Provider, PrimaryTarget))
	{
		const double ProviderCenter = Provider.Snapshot.OriginalPosition.Y + Provider.Snapshot.Size.Y * 0.5;
		const double TargetCenter = PrimaryTarget.Snapshot.OriginalPosition.Y + PrimaryTarget.Snapshot.Size.Y * 0.5;
		return ProviderCenter <= TargetCenter ? EProviderSide::Above : EProviderSide::Below;
	}
	return TargetPortOrder * 2 < PrimaryTarget.Ports.Num() ? EProviderSide::Above : EProviderSide::Below;
}

bool FLayoutBuilder::UsesAuthoredPositions(const FNodeState& A, const FNodeState& B) const
{ return IsPreserveMode() && A.Snapshot.bHasOriginalPosition && B.Snapshot.bHasOriginalPosition; }

bool FLayoutBuilder::PureWaveCandidateLess(const FPureWaveCandidate& A, const FPureWaveCandidate& B) const
{
	if (A.HasSharedTargets() != B.HasSharedTargets()) { return !A.HasSharedTargets(); }
	if (A.PrimaryTarget != B.PrimaryTarget) { return PrimaryTargetLess(A.PrimaryTarget, B.PrimaryTarget); }
	if (A.ProviderSide != B.ProviderSide) { return A.ProviderSide == EProviderSide::Above; }
	if (A.TargetPortOrder != B.TargetPortOrder)
	{
		return A.ProviderSide == EProviderSide::Above ? A.TargetPortOrder > B.TargetPortOrder
													  : A.TargetPortOrder < B.TargetPortOrder;
	}
	return ProviderTieLess(ProviderTieKeyOf(A.Node), ProviderTieKeyOf(B.Node));
}

bool FLayoutBuilder::PrimaryTargetLess(const int32 A, const int32 B) const
{
	const FVector2D& LeftPosition = Nodes[A].Position;
	const FVector2D& RightPosition = Nodes[B].Position;
	if (LeftPosition.Y != RightPosition.Y) { return LeftPosition.Y < RightPosition.Y; }
	if (LeftPosition.X != RightPosition.X) { return LeftPosition.X < RightPosition.X; }
	return ReadingNodeLess(A, B);
}

FProviderTieKey FLayoutBuilder::ProviderTieKeyOf(const int32 NodeIndex) const
{
	const FNodeSnapshot& Provider = Nodes[NodeIndex].Snapshot;
	const bool bUsesAuthoredY = IsPreserveMode() && Provider.bHasOriginalPosition;
	return FProviderTieKey{
		Provider.Key.Value,
		bUsesAuthoredY ? TOptional<double>(Provider.OriginalPosition.Y) : TOptional<double>(),
	};
}

TMap<int64, double> FLayoutBuilder::ProviderColumnWidths(const TArray<FPureWaveCandidate>& Candidates) const
{
	TMap<int64, double> Widths;
	for (const FPureWaveCandidate& Candidate : Candidates)
	{
		double& Width = Widths.FindOrAdd(Candidate.ProviderColumnKey);
		Width = FMath::Max(Width, Nodes[Candidate.Node].Snapshot.Size.X);
	}
	return Widths;
}

double FLayoutBuilder::PureVerticalClearance() const
{ return FMath::Max(Settings.CollisionClearance, Settings.PureNodeVerticalSpacing); }

TArray<FRect> FLayoutBuilder::PlacedNodeObstacles(const FComponentState& Component) const
{
	TArray<FRect> Obstacles;
	const double VerticalClearance = PureVerticalClearance();
	for (const int32 NodeIndex : Component.Nodes)
	{
		const FNodeState& Node = Nodes[NodeIndex];
		if (Node.bPlaced) { Obstacles.Add(MakeNodeObstacle(Node, Settings.CollisionClearance, VerticalClearance)); }
	}
	AddDataLaneObstacles(Component, Obstacles);
	return Obstacles;
}

void FLayoutBuilder::PlaceDataOnlyAnchors(FComponentState& Component, TArray<int32>& RemainingPureNodes)
{
	TArray<int32> Sinks = DataOnlySinks(RemainingPureNodes);
	if (IsPreserveMode())
	{
		Sinks.Sort([this](const int32 A, const int32 B) { return AuthoredNodeLess(A, B); });
	}
	PlaceDataOnlySinks(Component, Sinks);
	TSet<int32> Anchors;
	Anchors.Append(Sinks);
	RemainingPureNodes.RemoveAll([&Anchors](const int32 NodeIndex) { return Anchors.Contains(NodeIndex); });
}

bool FLayoutBuilder::HasRemainingDataTarget(const int32 NodeIndex, const TArray<int32>& RemainingPureNodes) const
{
	return Nodes[NodeIndex].DataOut.ContainsByPredicate(
		[this, &RemainingPureNodes](const int32 EdgeIndex)
		{ return RemainingPureNodes.Contains(DataEdges[EdgeIndex].TargetNode); }
	);
}

TArray<int32> FLayoutBuilder::DataOnlySinks(const TArray<int32>& RemainingPureNodes)
{
	TArray<int32> Sinks;
	for (const int32 NodeIndex : RemainingPureNodes)
	{
		if (!HasRemainingDataTarget(NodeIndex, RemainingPureNodes)) { Sinks.Add(NodeIndex); }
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
	return Sinks;
}

FRect FLayoutBuilder::AnchorFootprint(const FNodeState& Node) const
{
	const FVector2D Size = Node.Snapshot.Size;
	if (!Settings.bStackFootprintAnchors || !UsesInputStacks() || Node.StackBlock.Y <= 0.0)
	{
		return FRect{ 0.0, 0.0, Size.X, Size.Y };
	}
	return FRect{ 0.0, -Node.StackAbove, FMath::Max(Size.X, Node.StackBlock.X), Node.StackBlock.Y - Node.StackAbove };
}

void FLayoutBuilder::PlaceDataOnlySinks(const FComponentState& Component, const TConstArrayView<int32> Sinks)
{
	FAnchorStack Stack{ PlacedNodeObstacles(Component), PureVerticalClearance(), 0.0 };
	for (const int32 NodeIndex : Sinks)
	{
		PlaceDataOnlySink(Component, Nodes[NodeIndex], Stack);
	}
}

void FLayoutBuilder::PlaceDataOnlySink(const FComponentState& Component, FNodeState& Node, FAnchorStack& Stack)
{
	double PositionX = 0.0;
	if (IsPreserveMode() && Component.bHasAuthoredAnchor && Node.Snapshot.bHasOriginalPosition)
	{
		PositionX = SnapNearest(Node.Snapshot.OriginalPosition.X - Component.AuthoredAnchor.X, LayoutCell());
		Stack.DesiredY = SnapNearest(Node.Snapshot.OriginalPosition.Y - Component.AuthoredAnchor.Y, LayoutCell());
	}
	const FRect Box = AnchorFootprint(Node);
	const FVector2D BoxSize{ Box.Right - Box.Left, Box.Bottom - Box.Top };
	const double PositionY = FindCollisionFreeY(BoxSize, PositionX + Box.Left, Stack.DesiredY + Box.Top, Stack.Obstacles)
						   - Box.Top;
	Node.Position = FVector2D{ PositionX, PositionY };
	Node.bPlaced = true;
	Stack.Obstacles.Add(
		FRect{
			PositionX + Box.Left - Settings.CollisionClearance,
			PositionY + Box.Top - Stack.VerticalClearance,
			PositionX + Box.Right + Settings.CollisionClearance,
			PositionY + Box.Bottom + Stack.VerticalClearance,
		}
	);
	Stack.DesiredY = PositionY + Box.Bottom + Settings.PureNodeVerticalSpacing;
}

void FLayoutBuilder::AddDataLaneObstacles(const FComponentState& Component, TArray<FRect>& Obstacles) const
{
	if (!UsesDataVirtualChains() || Component.Vertices.IsEmpty()) { return; }
	const int32 ComponentIndex = Vertices[Component.Vertices[0]].Component;
	const double Clearance = Settings.CollisionClearance;
	for (const FDataChainState& Chain : DataChains)
	{
		if (Nodes[Chain.SourceNode].Component != ComponentIndex) { continue; }
		for (int32 Index = 1; Index < Chain.Vertices.Num(); ++Index)
		{
			const FVertexState& Dummy = Vertices[Chain.Vertices[Index]];
			double NextX = Dummy.Position.X + Clearance;
			for (const int32 SegmentIndex : Dummy.OutSegments)
			{
				NextX = FMath::Max(NextX, Vertices[Segments[SegmentIndex].TargetVertex].Position.X);
			}
			const FVector2D& Point = Dummy.Position;
			Obstacles.Add(FRect{ Point.X - Clearance, Point.Y - Clearance, NextX, Point.Y + Clearance });
		}
	}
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
	for (const FComponentState& Component : Components)
	{
		BuildComponentSliceKeys(Component);
	}
}

void FLayoutBuilder::BuildComponentSliceKeys(const FComponentState& Component)
{
	TSet<int32> Assigned;
	for (int32 RootIndex = 0; RootIndex < Component.Roots.Num(); ++RootIndex)
	{
		OfferSliceKey(Assigned, Component.Roots[RootIndex], TArray<int32>{ RootIndex });
	}
	for (const int32 NodeIndex : ExecutionNodesByRank(Component))
	{
		AssignChildSliceKeys(NodeIndex, Assigned);
	}
}

TArray<int32> FLayoutBuilder::ExecutionNodesByRank(const FComponentState& Component) const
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
	return ExecutionNodes;
}

void FLayoutBuilder::OfferSliceKey(TSet<int32>& Assigned, const int32 NodeIndex, TArray<int32> Key)
{
	FNodeState& Node = Nodes[NodeIndex];
	if (Assigned.Contains(NodeIndex) && !SliceKeyLess(Key, Node.SliceKey)) { return; }
	Node.SliceKey = MoveTemp(Key);
	Assigned.Add(NodeIndex);
}

void FLayoutBuilder::AssignChildSliceKeys(const int32 NodeIndex, TSet<int32>& Assigned)
{
	if (!Assigned.Contains(NodeIndex)) { OfferSliceKey(Assigned, NodeIndex, TArray<int32>{ 0 }); }
	const TArray<int32> Key = Nodes[NodeIndex].SliceKey;
	const TArray<int32> Children = OrderedSliceChildren(NodeIndex, Key);
	for (int32 ChildIndex = 0; ChildIndex < Children.Num(); ++ChildIndex)
	{
		TArray<int32> ChildKey = Key;
		if (Children.Num() > 1) { ChildKey.Add(ChildIndex); }
		OfferSliceKey(Assigned, Children[ChildIndex], MoveTemp(ChildKey));
	}
}

int32 FLayoutBuilder::FindSpineChild(const int32 NodeIndex, const TArray<int32>& Children) const
{
	for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
	{
		const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		if (GetPort(Edge.SourceNode, Edge.SourcePort).Snapshot.bPreferredExecutionPort && Children.Contains(Edge.TargetNode))
		{
			return Edge.TargetNode;
		}
	}
	return INDEX_NONE;
}

TArray<int32> FLayoutBuilder::OrderedSliceChildren(const int32 NodeIndex, const TArray<int32>& Key)
{
	TArray<int32> Children = ForwardExecutionChildren(NodeIndex);
	const int32 SpineChild = FindSpineChild(NodeIndex, Children);
	if (Settings.bSharedArmMajoritySide && Children.Num() > 1 && SpineChild != INDEX_NONE)
	{
		OrderChildrenByMajoritySide(NodeIndex, SpineChild, Children);
	}
	const int32 Above = Children.Num() > 1 ? Children.Find(SpineChild) : 0;
	if (Above > 0)
	{
		Children.RemoveAt(Above);
		Children.Insert(SpineChild, 0);
		AboveSliceCounts.Add(SliceKeyString(Nodes[NodeIndex].Component, Key), Above);
	}
	return Children;
}

void FLayoutBuilder::OrderChildrenByMajoritySide(const int32 NodeIndex, const int32 SpineChild, TArray<int32>& Children) const
{
	TMap<int32, int32> Balance;
	bool bPastSpine = false;
	for (const int32 EdgeIndex : Nodes[NodeIndex].ExecutionOut)
	{
		const int32 Target = ExecutionEdges[EdgeIndex].TargetNode;
		if (Target == SpineChild && !bPastSpine)
		{
			bPastSpine = true;
			continue;
		}
		if (Target == SpineChild || !Children.Contains(Target)) { continue; }
		Balance.FindOrAdd(Target) += bPastSpine ? -1 : 1;
	}
	const int32 SpineIndex = Children.Find(SpineChild);
	TArray<int32> AboveChildren;
	TArray<int32> BelowChildren;
	for (int32 ChildIndex = 0; ChildIndex < Children.Num(); ++ChildIndex)
	{
		const int32 Child = Children[ChildIndex];
		if (Child == SpineChild) { continue; }
		const int32 Score = Balance.FindRef(Child);
		const bool bAbove = Score != 0 ? Score > 0 : ChildIndex < SpineIndex;
		(bAbove ? AboveChildren : BelowChildren).Add(Child);
	}
	Children = MoveTemp(AboveChildren);
	Children.Add(SpineChild);
	Children.Append(BelowChildren);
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

class FLayoutBuilder::FBranchSliceSeparator
{
public:
	FBranchSliceSeparator(FLayoutBuilder& InLayout, const FSliceComments& InComments, const FComponentState& Component);

	void SeparateSlices();
	void ClearJoinCollisions();

private:
	[[nodiscard]]
	int32 JoinOf(int32 NodeIndex) const;
	void AddNodeMembers(const FComponentState& Component);
	[[nodiscard]]
	FSliceMember ExecutionNodeMember(int32 NodeIndex) const;
	[[nodiscard]]
	FSliceMember DataNodeMember(int32 NodeIndex) const;
	void AddExecutionEdgeMembers();
	void AddExecutionEdgeVertices(const FExecutionEdgeState& Edge);
	void AddDataChainMembers();
	void AddDataChainVertices(const FDataChainState& Chain);
	[[nodiscard]]
	TArray<FSliceReader> LaterReaders(const FDataChainState& Chain, int32 Vertex) const;
	[[nodiscard]]
	FSliceReader ReaderOf(const TArray<int32>& SourceKey, int32 TargetNode) const;
	void AddFitWires();
	[[nodiscard]]
	FSliceMemberIndex IndexMembers() const;
	void AddFitPath(const FSliceFitPath& Path, const FSliceMemberIndex& Index);
	[[nodiscard]]
	FVector2D VertexAnchorOffset(int32 Vertex, EVertexAnchor Anchor) const;
	[[nodiscard]]
	FVector2D PortOffset(int32 NodeIndex, int32 PortIndex) const;

	[[nodiscard]]
	FRect MemberRect(const FSliceMember& Member) const;
	[[nodiscard]]
	FVector2D MemberOrigin(const FSliceMember& Member) const;
	[[nodiscard]]
	FRect WireRect(const FSliceFitWire& Wire) const;
	void MoveMember(const FSliceMember& Member, double Delta);

	void SeparateChildrenOf(const TArray<int32>& Prefix);
	[[nodiscard]]
	int32 AboveSlotCount(const TArray<int32>& Prefix) const;
	void SeparateSlot(const FSliceSlot& Slot);
	[[nodiscard]]
	FSliceExtent MeasureExtent(const FSliceSlot& Slot) const;
	void AddLeavingWidth(const FSliceMember& Member, FSliceExtent& Extent) const;
	void AddSliceMember(int32 MemberIndex, FSliceExtent& Extent) const;
	void AddMemberGroups(const FSliceMember& Member, TArray<int32>& Groups) const;
	[[nodiscard]]
	FSliceNeighbours CollectNeighbours(const FSliceSlot& Slot, const FSliceExtent& Extent) const;
	[[nodiscard]]
	TMap<int32, FRect> ForeignCommentFrames(const TArray<const FSliceMember*>& Placed, const TArray<int32>& SliceGroups) const;
	void AddForeignFrames(const FSliceMember& Member, const TArray<int32>& SliceGroups, TMap<int32, FRect>& Frames) const;
	[[nodiscard]]
	FSliceNeighbourBox NeighbourBox(
		const FSliceMember& Member, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
	) const;
	[[nodiscard]]
	TOptional<double> NeighbourEdge(const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours) const;
	[[nodiscard]]
	TOptional<double> WholeSliceEdge(const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours) const;
	[[nodiscard]]
	bool IsClearOfSlice(const FSliceNeighbourBox& Box, const FRect& Slice) const;
	[[nodiscard]]
	TOptional<double> FittedSliceEdge(const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours) const;
	[[nodiscard]]
	FSliceFitItems CollectFitItems(const FSliceExtent& Extent) const;
	[[nodiscard]]
	bool IsSliceItem(int32 MemberIndex, const FSliceExtent& Extent) const;
	[[nodiscard]]
	TOptional<FRect> SliceCommentFrame(int32 Group, const FSliceExtent& Extent) const;
	void FitAgainstItems(FSliceEdge& Edge, const FSliceNeighbourBox& Other, const FRect& Slice, const TArray<FRect>& Items) const;
	void FitAgainstSliceFrames(
		FSliceEdge& Edge,
		const FSliceMember& Member,
		const FRect& Rect,
		const FRect& Slice,
		const TArray<TPair<int32, FRect>>& Frames
	) const;
	void FitPlacedWires(FSliceEdge& Edge, const FSliceNeighbours& Neighbours, const FRect& Slice, const TArray<FRect>& Items) const;
	void AddFitEdge(FSliceEdge& Edge, const FSliceNeighbourBox& Other, const FRect& Own, const FRect& Slice) const;
	[[nodiscard]]
	TOptional<double> SliceDelta(ESliceSide Side, const FRect& Slice, double Edge) const;
	[[nodiscard]]
	double TargetTopAbove(const FRect& Slice, double Edge) const;
	[[nodiscard]]
	double TargetTopBelow(const FRect& Slice, double Edge) const;
	[[nodiscard]]
	bool IsWantedMove(ESliceSide Side, double Delta) const;
	void MoveSlot(const FSliceSlot& Slot, double Delta);

	[[nodiscard]]
	TArray<int32> JoinHeadsInRankOrder() const;
	void ClearJoinCollision(int32 Head);
	[[nodiscard]]
	bool DoesJoinCollide(int32 Head) const;
	[[nodiscard]]
	bool DoesRectTouchOtherJoin(const FRect& Rect, int32 Head) const;
	void MoveJoin(int32 Head, double Delta);

	[[nodiscard]]
	bool UsesFit() const;
	[[nodiscard]]
	bool MovesTowardSpine() const;
	[[nodiscard]]
	bool RespectsComments() const;
	[[nodiscard]]
	double Cell() const;

	FLayoutBuilder& Layout;
	const FSliceComments& Comments;
	int32 ComponentIndex{ INDEX_NONE };
	double Gap{ 0.0 };
	TMap<int32, int32> JoinHeads;
	TArray<FSliceMember> Members;
	TArray<FSliceFitWire> FitWires;
};

FLayoutBuilder::FBranchSliceSeparator::FBranchSliceSeparator(
	FLayoutBuilder& InLayout, const FSliceComments& InComments, const FComponentState& Component
)
	: Layout(InLayout)
	, Comments(InComments)
	, ComponentIndex(InLayout.Nodes[Component.Nodes[0]].Component)
	, Gap(InLayout.LayoutCell() * static_cast<double>(InLayout.Settings.BranchPathGapCells))
	, JoinHeads(InLayout.Settings.bBranchSlicesClearOverlapOnly ? InLayout.BuildSliceJoins(Component) : TMap<int32, int32>{})
{
	AddNodeMembers(Component);
	AddExecutionEdgeMembers();
	AddDataChainMembers();
	AddFitWires();
}

int32 FLayoutBuilder::FBranchSliceSeparator::JoinOf(const int32 NodeIndex) const
{
	const int32* Head = JoinHeads.Find(NodeIndex);
	return Head != nullptr ? *Head : INDEX_NONE;
}

void FLayoutBuilder::FBranchSliceSeparator::AddNodeMembers(const FComponentState& Component)
{
	for (const int32 NodeIndex : Component.Nodes)
	{
		const FNodeState& Node = Layout.Nodes[NodeIndex];
		if (Layout.IsExecutionParticipant(Node))
		{
			Members.Add(ExecutionNodeMember(NodeIndex));
			continue;
		}
		if (Node.bPlaced) { Members.Add(DataNodeMember(NodeIndex)); }
	}
}

FSliceMember FLayoutBuilder::FBranchSliceSeparator::ExecutionNodeMember(const int32 NodeIndex) const
{ return FSliceMember{ NodeIndex, INDEX_NONE, Layout.Nodes[NodeIndex].SliceKey, JoinOf(NodeIndex) }; }

FSliceMember FLayoutBuilder::FBranchSliceSeparator::DataNodeMember(const int32 NodeIndex) const
{
	const int32 Owner = Layout.ResolveSliceOwner(NodeIndex);
	if (Owner == INDEX_NONE) { return FSliceMember{ NodeIndex, INDEX_NONE, TArray<int32>{ 0 }, INDEX_NONE }; }
	return FSliceMember{ NodeIndex, INDEX_NONE, Layout.Nodes[Owner].SliceKey, JoinOf(Owner) };
}

void FLayoutBuilder::FBranchSliceSeparator::AddExecutionEdgeMembers()
{
	for (const FExecutionEdgeState& Edge : Layout.ExecutionEdges)
	{
		if (Layout.Nodes[Edge.SourceNode].Component == ComponentIndex) { AddExecutionEdgeVertices(Edge); }
	}
}

void FLayoutBuilder::FBranchSliceSeparator::AddExecutionEdgeVertices(const FExecutionEdgeState& Edge)
{
	const TArray<int32>& SourceKey = Layout.Nodes[Edge.SourceNode].SliceKey;
	const TArray<int32>& TargetKey = Layout.Nodes[Edge.TargetNode].SliceKey;
	const ESliceMembership Membership = WireMembership(SourceKey, TargetKey);
	const TArray<int32>& Key = Membership == ESliceMembership::Leaving ? SourceKey : TargetKey;
	for (const int32 Vertex : ChainMiddle(Edge.Chain))
	{
		Members.Add(FSliceMember{ INDEX_NONE, Vertex, Key, JoinOf(Edge.TargetNode), Membership });
	}
}

void FLayoutBuilder::FBranchSliceSeparator::AddDataChainMembers()
{
	if (!Layout.UsesDataVirtualChains()) { return; }
	for (const FDataChainState& Chain : Layout.DataChains)
	{
		if (Layout.Nodes[Chain.SourceNode].Component == ComponentIndex) { AddDataChainVertices(Chain); }
	}
}

void FLayoutBuilder::FBranchSliceSeparator::AddDataChainVertices(const FDataChainState& Chain)
{
	for (int32 Index = 1; Index < Chain.Vertices.Num(); ++Index)
	{
		const int32 Vertex = Chain.Vertices[Index];
		Members.Add(MergeReaders(Vertex, LaterReaders(Chain, Vertex)));
	}
}

TArray<FSliceReader> FLayoutBuilder::FBranchSliceSeparator::LaterReaders(const FDataChainState& Chain, const int32 Vertex) const
{
	const TArray<int32>& SourceKey = Layout.Nodes[Chain.SourceNode].SliceKey;
	const int32 Rank = Layout.Vertices[Vertex].Rank;
	TArray<FSliceReader> Readers;
	for (const int32 EdgeIndex : Chain.Edges)
	{
		const int32 TargetNode = Layout.DataEdges[EdgeIndex].TargetNode;
		if (Layout.Nodes[TargetNode].Rank > Rank) { Readers.Add(ReaderOf(SourceKey, TargetNode)); }
	}
	return Readers;
}

FSliceReader FLayoutBuilder::FBranchSliceSeparator::ReaderOf(const TArray<int32>& SourceKey, const int32 TargetNode) const
{
	const TArray<int32>& TargetKey = Layout.Nodes[TargetNode].SliceKey;
	const ESliceMembership Membership = WireMembership(SourceKey, TargetKey);
	const TArray<int32>& Key = Membership == ESliceMembership::Leaving ? SourceKey : TargetKey;
	return FSliceReader{ Key, JoinOf(TargetNode), Membership };
}

void FLayoutBuilder::FBranchSliceSeparator::AddFitWires()
{
	if (Layout.Settings.BranchSlicePacking != EBranchSlicePacking::ColumnsAndWires) { return; }
	const FSliceMemberIndex Index = IndexMembers();
	for (const FExecutionEdgeState& Edge : Layout.ExecutionEdges)
	{
		if (Layout.Nodes[Edge.SourceNode].Component == ComponentIndex)
		{
			AddFitPath(MakeFitPath(Edge, EVertexAnchor::Origin), Index);
		}
	}
	for (const FDataEdgeState& Edge : Layout.DataEdges)
	{
		if (Layout.Nodes[Edge.SourceNode].Component == ComponentIndex)
		{
			AddFitPath(MakeFitPath(Edge, EVertexAnchor::Centre), Index);
		}
	}
}

FSliceMemberIndex FLayoutBuilder::FBranchSliceSeparator::IndexMembers() const
{
	FSliceMemberIndex Index;
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const FSliceMember& Member = Members[MemberIndex];
		if (Member.Node != INDEX_NONE)
		{
			Index.NodeMembers.Add(Member.Node, MemberIndex);
			continue;
		}
		Index.VertexMembers.Add(Member.Vertex, MemberIndex);
	}
	return Index;
}

void FLayoutBuilder::FBranchSliceSeparator::AddFitPath(const FSliceFitPath& Path, const FSliceMemberIndex& Index)
{
	const int32* SourceMember = Index.NodeMembers.Find(Path.SourceNode);
	const int32* TargetMember = Index.NodeMembers.Find(Path.TargetNode);
	if (SourceMember == nullptr || TargetMember == nullptr) { return; }
	int32 Previous = *SourceMember;
	FVector2D PreviousOffset = PortOffset(Path.SourceNode, Path.SourcePort);
	for (const int32 Vertex : Path.Middle)
	{
		const int32* Member = Index.VertexMembers.Find(Vertex);
		if (Member == nullptr) { return; }
		const FVector2D Offset = VertexAnchorOffset(Vertex, Path.MiddleAnchor);
		FitWires.Add(FSliceFitWire{ Previous, PreviousOffset, *Member, Offset });
		Previous = *Member;
		PreviousOffset = Offset;
	}
	FitWires.Add(FSliceFitWire{ Previous, PreviousOffset, *TargetMember, PortOffset(Path.TargetNode, Path.TargetPort) });
}

FVector2D FLayoutBuilder::FBranchSliceSeparator::VertexAnchorOffset(const int32 Vertex, const EVertexAnchor Anchor) const
{ return Anchor == EVertexAnchor::Centre ? Layout.Vertices[Vertex].Size * 0.5 : FVector2D::ZeroVector; }

FVector2D FLayoutBuilder::FBranchSliceSeparator::PortOffset(const int32 NodeIndex, const int32 PortIndex) const
{ return Layout.GetPort(NodeIndex, PortIndex).Snapshot.Offset; }

FRect FLayoutBuilder::FBranchSliceSeparator::MemberRect(const FSliceMember& Member) const
{
	if (Member.Node != INDEX_NONE)
	{
		const FNodeState& Node = Layout.Nodes[Member.Node];
		return FRect{ Node.Position.X,
					  Node.Position.Y,
					  Node.Position.X + Node.Snapshot.Size.X,
					  Node.Position.Y + Node.Snapshot.Size.Y };
	}
	const FVector2D& Position = Layout.Vertices[Member.Vertex].Position;
	return FRect{ Position.X, Position.Y, Position.X, Position.Y };
}

FVector2D FLayoutBuilder::FBranchSliceSeparator::MemberOrigin(const FSliceMember& Member) const
{ return Member.Node != INDEX_NONE ? Layout.Nodes[Member.Node].Position : Layout.Vertices[Member.Vertex].Position; }

FRect FLayoutBuilder::FBranchSliceSeparator::WireRect(const FSliceFitWire& Wire) const
{
	const FVector2D From = MemberOrigin(Members[Wire.From]) + Wire.FromOffset;
	const FVector2D To = MemberOrigin(Members[Wire.To]) + Wire.ToOffset;
	return FRect{ FMath::Min(From.X, To.X), FMath::Min(From.Y, To.Y), FMath::Max(From.X, To.X), FMath::Max(From.Y, To.Y) };
}

void FLayoutBuilder::FBranchSliceSeparator::MoveMember(const FSliceMember& Member, const double Delta)
{
	if (Member.Node == INDEX_NONE)
	{
		Layout.Vertices[Member.Vertex].Position.Y += Delta;
		return;
	}
	FNodeState& Node = Layout.Nodes[Member.Node];
	Node.Position.Y += Delta;
	if (Node.Vertex != INDEX_NONE) { Layout.Vertices[Node.Vertex].Position.Y += Delta; }
}

void FLayoutBuilder::FBranchSliceSeparator::SeparateSlices()
{
	for (const TArray<int32>& Prefix : CollectSlicePrefixes(Members))
	{
		SeparateChildrenOf(Prefix);
	}
}

void FLayoutBuilder::FBranchSliceSeparator::SeparateChildrenOf(const TArray<int32>& Prefix)
{
	const TArray<int32> ChildIndices = SliceChildIndices(Members, Prefix);
	if (ChildIndices.Num() < 2) { return; }
	const FSlotSides Sides{ AboveSlotCount(Prefix) };
	for (const int32 Child : SliceSlotOrder(ChildIndices, Sides))
	{
		SeparateSlot(FSliceSlot{ Prefix, Child, Sides });
	}
}

int32 FLayoutBuilder::FBranchSliceSeparator::AboveSlotCount(const TArray<int32>& Prefix) const
{
	const int32* AboveCount = Layout.AboveSliceCounts.Find(SliceKeyString(ComponentIndex, Prefix));
	return AboveCount != nullptr ? *AboveCount : 0;
}

void FLayoutBuilder::FBranchSliceSeparator::SeparateSlot(const FSliceSlot& Slot)
{
	const FSliceExtent Extent = MeasureExtent(Slot);
	if (!Extent.Bounds.IsSet()) { return; }
	const FSliceNeighbours Neighbours = CollectNeighbours(Slot, Extent);
	const TOptional<double> Edge = NeighbourEdge(Slot, Extent, Neighbours);
	if (!Edge.IsSet()) { return; }
	const TOptional<double> Delta = SliceDelta(Slot.Side(), Extent.Bounds.GetValue(), Edge.GetValue());
	if (Delta.IsSet()) { MoveSlot(Slot, Delta.GetValue()); }
}

FSliceExtent FLayoutBuilder::FBranchSliceSeparator::MeasureExtent(const FSliceSlot& Slot) const
{
	FSliceExtent Extent;
	Extent.InSlice.Init(false, Members.Num());
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const FSliceMember& Member = Members[MemberIndex];
		if (!IsInChildSlice(Member, Slot)) { continue; }
		if (Member.Membership == ESliceMembership::Leaving)
		{
			AddLeavingWidth(Member, Extent);
			continue;
		}
		AddSliceMember(MemberIndex, Extent);
	}
	Extent.NarrowToOwnWidth();
	return Extent;
}

void FLayoutBuilder::FBranchSliceSeparator::AddLeavingWidth(const FSliceMember& Member, FSliceExtent& Extent) const
{
	if (MovesTowardSpine() && Member.Join == INDEX_NONE) { Extent.AddOwnWidth(MemberRect(Member)); }
}

void FLayoutBuilder::FBranchSliceSeparator::AddSliceMember(const int32 MemberIndex, FSliceExtent& Extent) const
{
	const FSliceMember& Member = Members[MemberIndex];
	Extent.InSlice[MemberIndex] = true;
	AddMemberGroups(Member, Extent.Groups);
	const FRect Rect = MemberRect(Member);
	Extent.AddSliceRect(Rect);
	if (Member.Join == INDEX_NONE) { Extent.AddOwnWidth(Rect); }
}

void FLayoutBuilder::FBranchSliceSeparator::AddMemberGroups(const FSliceMember& Member, TArray<int32>& Groups) const
{
	if (!RespectsComments() || Member.Node == INDEX_NONE) { return; }
	for (const int32 Group : Comments.NodeGroups[Member.Node])
	{
		Groups.AddUnique(Group);
	}
}

FSliceNeighbours FLayoutBuilder::FBranchSliceSeparator::CollectNeighbours(const FSliceSlot& Slot, const FSliceExtent& Extent) const
{
	FSliceNeighbours Neighbours;
	Neighbours.InPlaced.Init(false, Members.Num());
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const FSliceMember& Member = Members[MemberIndex];
		if (!IsSliceNeighbour(Member, Slot)) { continue; }
		Neighbours.Placed.Add(&Member);
		Neighbours.InPlaced[MemberIndex] = true;
	}
	Neighbours.ForeignFrames = ForeignCommentFrames(Neighbours.Placed, Extent.Groups);
	return Neighbours;
}

TMap<int32, FRect> FLayoutBuilder::FBranchSliceSeparator::ForeignCommentFrames(
	const TArray<const FSliceMember*>& Placed, const TArray<int32>& SliceGroups
) const
{
	TMap<int32, FRect> Frames;
	if (!RespectsComments()) { return Frames; }
	for (const FSliceMember* Member : Placed)
	{
		if (Member->Node != INDEX_NONE) { AddForeignFrames(*Member, SliceGroups, Frames); }
	}
	for (TPair<int32, FRect>& Frame : Frames)
	{
		Frame.Value = PadRect(Frame.Value, Comments.Padding);
	}
	return Frames;
}

void FLayoutBuilder::FBranchSliceSeparator::AddForeignFrames(
	const FSliceMember& Member, const TArray<int32>& SliceGroups, TMap<int32, FRect>& Frames
) const
{
	const FRect Rect = MemberRect(Member);
	for (const int32 Group : Comments.NodeGroups[Member.Node])
	{
		if (SliceGroups.Contains(Group)) { continue; }
		if (FRect* Frame = Frames.Find(Group))
		{
			*Frame = UnionRect(*Frame, Rect);
			continue;
		}
		Frames.Add(Group, Rect);
	}
}

FSliceNeighbourBox FLayoutBuilder::FBranchSliceSeparator::NeighbourBox(
	const FSliceMember& Member, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
) const
{
	FSliceNeighbourBox Box{ MemberRect(Member), 0.0 };
	if (!RespectsComments() || Member.Node == INDEX_NONE) { return Box; }
	const TArray<int32>& Groups = Comments.NodeGroups[Member.Node];
	for (const int32 Group : Groups)
	{
		if (const FRect* Frame = Neighbours.ForeignFrames.Find(Group)) { Box.Rect = UnionRect(Box.Rect, *Frame); }
	}
	if (IsOutsideAnySliceComment(Groups, Extent.Groups)) { Box.Reach = Comments.Padding; }
	return Box;
}

TOptional<double> FLayoutBuilder::FBranchSliceSeparator::NeighbourEdge(
	const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
) const
{
	if (UsesFit()) { return FittedSliceEdge(Slot, Extent, Neighbours); }
	return WholeSliceEdge(Slot, Extent, Neighbours);
}

TOptional<double> FLayoutBuilder::FBranchSliceSeparator::WholeSliceEdge(
	const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
) const
{
	FSliceEdge Edge{ Slot.Side() };
	for (const FSliceMember* Member : Neighbours.Placed)
	{
		const FSliceNeighbourBox Box = NeighbourBox(*Member, Extent, Neighbours);
		if (!IsClearOfSlice(Box, Extent.Bounds.GetValue())) { Edge.Add(WholeSliceEdgeValue(Edge.Side, Box)); }
	}
	return Edge.Value;
}

bool FLayoutBuilder::FBranchSliceSeparator::IsClearOfSlice(const FSliceNeighbourBox& Box, const FRect& Slice) const
{ return Layout.Settings.bBranchSlicesClearOverlapOnly && IsClearInX(Box, Slice, Cell()); }

TOptional<double> FLayoutBuilder::FBranchSliceSeparator::FittedSliceEdge(
	const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
) const
{
	const FRect& Slice = Extent.Bounds.GetValue();
	const FSliceFitItems Fit = CollectFitItems(Extent);
	FSliceEdge Edge{ Slot.Side() };
	for (const FSliceMember* Member : Neighbours.Placed)
	{
		const FSliceNeighbourBox Box = NeighbourBox(*Member, Extent, Neighbours);
		FitAgainstItems(Edge, Box, Slice, Fit.Items);
		FitAgainstSliceFrames(Edge, *Member, Box.Rect, Slice, Fit.Frames);
	}
	FitPlacedWires(Edge, Neighbours, Slice, Fit.Items);
	return Edge.Value;
}

FSliceFitItems FLayoutBuilder::FBranchSliceSeparator::CollectFitItems(const FSliceExtent& Extent) const
{
	FSliceFitItems Fit;
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		if (IsSliceItem(MemberIndex, Extent)) { Fit.Items.Add(MemberRect(Members[MemberIndex])); }
	}
	for (const FSliceFitWire& Wire : FitWires)
	{
		if (IsSliceItem(Wire.From, Extent) && IsSliceItem(Wire.To, Extent)) { Fit.Items.Add(WireRect(Wire)); }
	}
	for (const int32 Group : Extent.Groups)
	{
		const TOptional<FRect> Frame = SliceCommentFrame(Group, Extent);
		if (Frame.IsSet()) { Fit.Frames.Add({ Group, PadRect(Frame.GetValue(), Comments.Padding) }); }
	}
	return Fit;
}

bool FLayoutBuilder::FBranchSliceSeparator::IsSliceItem(const int32 MemberIndex, const FSliceExtent& Extent) const
{
	const bool bOwnsItsColumns = Members[MemberIndex].Join == INDEX_NONE || !Extent.OwnWidth.IsSet();
	return Extent.InSlice[MemberIndex] && bOwnsItsColumns;
}

TOptional<FRect> FLayoutBuilder::FBranchSliceSeparator::SliceCommentFrame(const int32 Group, const FSliceExtent& Extent) const
{
	TOptional<FRect> Frame;
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const int32 Node = Members[MemberIndex].Node;
		if (!Extent.InSlice[MemberIndex] || Node == INDEX_NONE || !Comments.NodeGroups[Node].Contains(Group))
		{
			continue;
		}
		const FRect Rect = MemberRect(Members[MemberIndex]);
		Frame = Frame.IsSet() ? UnionRect(Frame.GetValue(), Rect) : Rect;
	}
	return Frame;
}

void FLayoutBuilder::FBranchSliceSeparator::FitAgainstItems(
	FSliceEdge& Edge, const FSliceNeighbourBox& Other, const FRect& Slice, const TArray<FRect>& Items
) const
{
	for (const FRect& Item : Items)
	{
		AddFitEdge(Edge, Other, Item, Slice);
	}
}

void FLayoutBuilder::FBranchSliceSeparator::FitAgainstSliceFrames(
	FSliceEdge& Edge, const FSliceMember& Member, const FRect& Rect, const FRect& Slice, const TArray<TPair<int32, FRect>>& Frames
) const
{
	if (Member.Node == INDEX_NONE) { return; }
	const FSliceNeighbourBox Other{ Rect, 0.0 };
	for (const TPair<int32, FRect>& Frame : Frames)
	{
		if (!Comments.NodeGroups[Member.Node].Contains(Frame.Key)) { AddFitEdge(Edge, Other, Frame.Value, Slice); }
	}
}

void FLayoutBuilder::FBranchSliceSeparator::FitPlacedWires(
	FSliceEdge& Edge, const FSliceNeighbours& Neighbours, const FRect& Slice, const TArray<FRect>& Items
) const
{
	for (const FSliceFitWire& Wire : FitWires)
	{
		if (Neighbours.InPlaced[Wire.From] && Neighbours.InPlaced[Wire.To])
		{
			FitAgainstItems(Edge, FSliceNeighbourBox{ WireRect(Wire), 0.0 }, Slice, Items);
		}
	}
}

void FLayoutBuilder::FBranchSliceSeparator::AddFitEdge(
	FSliceEdge& Edge, const FSliceNeighbourBox& Other, const FRect& Own, const FRect& Slice
) const
{
	if (!IsClearInX(Other, Own, Cell())) { Edge.Add(FitEdgeValue(Edge.Side, Other, Own, Slice)); }
}

TOptional<double> FLayoutBuilder::FBranchSliceSeparator::SliceDelta(const ESliceSide Side, const FRect& Slice, const double Edge) const
{
	const double TargetTop = Side == ESliceSide::Above ? TargetTopAbove(Slice, Edge) : TargetTopBelow(Slice, Edge);
	const double Delta = TargetTop - Slice.Top;
	if (!IsWantedMove(Side, Delta)) { return {}; }
	return Delta;
}

double FLayoutBuilder::FBranchSliceSeparator::TargetTopAbove(const FRect& Slice, const double Edge) const
{
	const double Height = Slice.Bottom - Slice.Top;
	const double Nearest = FMath::FloorToDouble((Edge - Gap - Height) / Cell()) * Cell();
	if (MovesTowardSpine()) { return Nearest; }
	return FMath::Min(Nearest, FMath::FloorToDouble(Slice.Top / Cell()) * Cell());
}

double FLayoutBuilder::FBranchSliceSeparator::TargetTopBelow(const FRect& Slice, const double Edge) const
{
	const double Nearest = SnapUp(Edge + Gap, Cell());
	if (MovesTowardSpine()) { return Nearest; }
	return FMath::Max(Nearest, SnapUp(Slice.Top, Cell()));
}

bool FLayoutBuilder::FBranchSliceSeparator::IsWantedMove(const ESliceSide Side, const double Delta) const
{
	if (MovesTowardSpine()) { return !FMath::IsNearlyZero(Delta); }
	return Side == ESliceSide::Above ? Delta < 0.0 : Delta > 0.0;
}

void FLayoutBuilder::FBranchSliceSeparator::MoveSlot(const FSliceSlot& Slot, const double Delta)
{
	for (const FSliceMember& Member : Members)
	{
		if (IsInChildSlice(Member, Slot)) { MoveMember(Member, Delta); }
	}
}

void FLayoutBuilder::FBranchSliceSeparator::ClearJoinCollisions()
{
	for (const int32 Head : JoinHeadsInRankOrder())
	{
		ClearJoinCollision(Head);
	}
}

TArray<int32> FLayoutBuilder::FBranchSliceSeparator::JoinHeadsInRankOrder() const
{
	TArray<int32> Heads;
	for (const TPair<int32, int32>& Pair : JoinHeads)
	{
		Heads.AddUnique(Pair.Value);
	}
	const TArray<FNodeState>& LayoutNodes = Layout.Nodes;
	Heads.Sort(
		[&LayoutNodes](const int32 A, const int32 B)
		{
			if (LayoutNodes[A].Rank != LayoutNodes[B].Rank) { return LayoutNodes[A].Rank < LayoutNodes[B].Rank; }
			return StableLess(LayoutNodes[A].Snapshot.Key.Value, LayoutNodes[B].Snapshot.Key.Value);
		}
	);
	return Heads;
}

void FLayoutBuilder::FBranchSliceSeparator::ClearJoinCollision(const int32 Head)
{
	if (!DoesJoinCollide(Head)) { return; }
	const FNodeState& HeadNode = Layout.Nodes[Head];
	const double Step = Layout.IsSliceAbove(HeadNode.Component, HeadNode.SliceKey) ? -Cell() : Cell();
	int32 Steps = 0;
	do
	{
		MoveJoin(Head, Step);
		++Steps;
	}
	while (Steps < MaxSliceJoinSteps && DoesJoinCollide(Head));
	if (DoesJoinCollide(Head)) { MoveJoin(Head, -Step * static_cast<double>(Steps)); }
}

bool FLayoutBuilder::FBranchSliceSeparator::DoesJoinCollide(const int32 Head) const
{
	for (const FSliceMember& Member : Members)
	{
		if (Member.Node == INDEX_NONE || Member.Join != Head) { continue; }
		if (DoesRectTouchOtherJoin(MemberRect(Member), Head)) { return true; }
	}
	return false;
}

bool FLayoutBuilder::FBranchSliceSeparator::DoesRectTouchOtherJoin(const FRect& Rect, const int32 Head) const
{
	for (const FSliceMember& Other : Members)
	{
		if (Other.Node == INDEX_NONE || Other.Join == Head) { continue; }
		if (!AreRectsApart(Rect, MemberRect(Other), Cell())) { return true; }
	}
	return false;
}

void FLayoutBuilder::FBranchSliceSeparator::MoveJoin(const int32 Head, const double Delta)
{
	for (const FSliceMember& Member : Members)
	{
		if (Member.Join == Head) { MoveMember(Member, Delta); }
	}
}

bool FLayoutBuilder::FBranchSliceSeparator::UsesFit() const
{ return Layout.Settings.BranchSlicePacking != EBranchSlicePacking::WholeSlice; }

bool FLayoutBuilder::FBranchSliceSeparator::MovesTowardSpine() const
{ return Layout.Settings.bBranchSlicesMoveTowardSpine; }

bool FLayoutBuilder::FBranchSliceSeparator::RespectsComments() const
{ return Comments.Mode == ESliceCommentMode::Respect; }

double FLayoutBuilder::FBranchSliceSeparator::Cell() const { return Layout.LayoutCell(); }

FSliceComments FLayoutBuilder::CollectSliceComments() const
{
	FSliceComments Comments;
	Comments.Padding = Settings.CommentPadding;
	const bool bRespectComments = Settings.CommentPadding > 0.0 && !Snapshot.CommentGroups.IsEmpty();
	if (!bRespectComments) { return Comments; }
	Comments.Mode = ESliceCommentMode::Respect;
	Comments.NodeGroups.SetNum(Nodes.Num());
	for (int32 GroupIndex = 0; GroupIndex < Snapshot.CommentGroups.Num(); ++GroupIndex)
	{
		for (const FNodeKey& Key : Snapshot.CommentGroups[GroupIndex].Members)
		{
			if (const int32* NodeIndex = NodeByKey.Find(Key)) { Comments.NodeGroups[*NodeIndex].AddUnique(GroupIndex); }
		}
	}
	return Comments;
}

void FLayoutBuilder::SeparateBranchSlices()
{
	if (!UsesBranchSlices()) { return; }
	const FSliceComments Comments = CollectSliceComments();
	for (const FComponentState& Component : Components)
	{
		if (!HasExecutionParticipant(Component)) { continue; }
		FBranchSliceSeparator Separator(*this, Comments, Component);
		Separator.SeparateSlices();
		Separator.ClearJoinCollisions();
	}
}

TMap<int32, int32> FLayoutBuilder::BuildSliceJoins(const FComponentState& Component) const
{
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

int32 FLayoutBuilder::OuterSliceSide(const int32 Component, const TArray<int32>& Key, const int32 FromDepth) const
{
	for (int32 Depth = FMath::Max(1, FromDepth); Depth < Key.Num(); ++Depth)
	{
		if (Key[Depth] == 0) { continue; }
		const int32* AboveCount = AboveSliceCounts.Find(SliceKeyString(Component, TArray<int32>(Key.GetData(), Depth)));
		return AboveCount != nullptr && Key[Depth] <= *AboveCount ? 1 : -1;
	}
	return 0;
}

void FLayoutBuilder::BuildJoinLaneConstraints()
{
	if (!UsesBranchSlices() || !Settings.bJoinLanesTowardSpine) { return; }
	for (const FComponentState& Component : Components)
	{
		if (!HasExecutionParticipant(Component)) { continue; }
		const FJoinLanePoints Lanes = CollectJoinLanePoints(Component);
		JoinLaneHeads.Append(Lanes.Heads);
		AppendAcyclicJoinLanes(Component, JoinLaneConstraintsByRank(Component, Lanes));
	}
}

TArray<int32> FLayoutBuilder::SortedSliceJoinHeads(const FComponentState& Component) const
{
	TArray<int32> Heads;
	for (const TPair<int32, int32>& Pair : BuildSliceJoins(Component))
	{
		if (Pair.Key == Pair.Value) { Heads.Add(Pair.Key); }
	}
	Heads.Sort([this](const int32 A, const int32 B)
			   { return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value); });
	return Heads;
}

FJoinEntryWires FLayoutBuilder::JoinEntryWires(const FNodeState& Join) const
{
	FJoinEntryWires Entry;
	Entry.Scope = Join.SliceKey.Num();
	for (const int32 EdgeIndex : Join.ExecutionIn)
	{
		const FExecutionEdgeState& Edge = ExecutionEdges[EdgeIndex];
		const FNodeState& Source = Nodes[Edge.SourceNode];
		if (Source.Component != Join.Component || Source.Rank >= Join.Rank) { continue; }
		if (!EntersArmFromOutside(Join.SliceKey, Source.SliceKey)) { continue; }
		const int32 Shared = SharedPrefixLength(Join.SliceKey, Source.SliceKey);
		Entry.Scope = FMath::Min(Entry.Scope, Shared);
		for (int32 ChainIndex = 1; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
		{
			Entry.WirePoints.Add(TPair<int32, int32>(Edge.Chain[ChainIndex], Shared));
		}
	}
	return Entry;
}

FJoinLanePoints FLayoutBuilder::CollectJoinLanePoints(const FComponentState& Component) const
{
	FJoinLanePoints Lanes;
	for (const int32 Head : SortedSliceJoinHeads(Component))
	{
		const FNodeState& Join = Nodes[Head];
		const FJoinEntryWires Entry = JoinEntryWires(Join);
		const int32 Side = OuterSliceSide(Join.Component, Join.SliceKey, Entry.Scope);
		if (Side == 0) { continue; }
		Lanes.Heads.Add(Head);
		Lanes.Add(FJoinLanePoint{ Join.Vertex, TArray<int32>(Join.SliceKey.GetData(), Entry.Scope), Side });
		for (const TPair<int32, int32>& Wire : Entry.WirePoints)
		{
			Lanes.Add(FJoinLanePoint{ Wire.Key, TArray<int32>(Join.SliceKey.GetData(), Wire.Value), Side });
		}
	}
	return Lanes;
}

TMap<int32, TArray<FOrderConstraint>> FLayoutBuilder::JoinLaneConstraintsByRank(
	const FComponentState& Component, const FJoinLanePoints& Lanes
) const
{
	TMap<int32, TArray<FOrderConstraint>> ByRank;
	for (const FJoinLanePoint& Point : Lanes.Points)
	{
		const int32 Rank = Vertices[Point.Vertex].Rank;
		for (const int32 Other : Component.Layers[Rank])
		{
			if (TOptional<FOrderConstraint> Constraint = JoinLaneConstraint(Point, Other, Lanes.PointVertices))
			{
				ByRank.FindOrAdd(Rank).Add(MoveTemp(*Constraint));
			}
		}
	}
	return ByRank;
}

TOptional<FOrderConstraint> FLayoutBuilder::JoinLaneConstraint(
	const FJoinLanePoint& Point, const int32 Other, const TSet<int32>& PointVertices
) const
{
	if (PointVertices.Contains(Other) || Vertices[Other].bVirtual) { return {}; }
	const FNodeState& OtherNode = Nodes[Vertices[Other].Node];
	if (!SliceKeyHasPrefix(OtherNode.SliceKey, Point.Scope)) { return {}; }
	const int32 OtherSide = OuterSliceSide(OtherNode.Component, OtherNode.SliceKey, Point.Scope.Num());
	if (OtherSide == -Point.Side) { return {}; }
	const FString& Subject = Vertices[Point.Vertex].StableKey;
	if (IsOtherFirstOnLane(OtherSide, Point.Side)) { return FOrderConstraint{ Other, Point.Vertex, Subject }; }
	return FOrderConstraint{ Point.Vertex, Other, Subject };
}

FSparseOrderGraph FLayoutBuilder::LayerOrderGraph(const TArray<int32>& Layer, const TArray<FOrderConstraint>& Lane) const
{
	FSparseOrderGraph Graph;
	for (const int32 VertexIndex : Layer)
	{
		Graph.InDegree.Add(VertexIndex, 0);
	}
	for (const TArray<FOrderConstraint>* Set : { &BranchConstraints, &Lane })
	{
		for (const FOrderConstraint& Constraint : *Set)
		{
			if (!Graph.InDegree.Contains(Constraint.Before) || !Graph.InDegree.Contains(Constraint.After)) { continue; }
			Graph.Out.FindOrAdd(Constraint.Before).Add(Constraint.After);
			++Graph.InDegree.FindChecked(Constraint.After);
		}
	}
	return Graph;
}

void FLayoutBuilder::AppendAcyclicJoinLanes(const FComponentState& Component, const TMap<int32, TArray<FOrderConstraint>>& LanesByRank)
{
	for (int32 Rank = 0; Rank < Component.Layers.Num(); ++Rank)
	{
		const TArray<FOrderConstraint>* Lane = LanesByRank.Find(Rank);
		if (Lane == nullptr) { continue; }
		const TArray<int32>& Layer = Component.Layers[Rank];
		if (CountTopologicallyVisited(Layer, LayerOrderGraph(Layer, *Lane)) == Layer.Num())
		{
			JoinLaneConstraints.Append(*Lane);
		}
	}
}

bool FLayoutBuilder::IsSliceAbove(const int32 Component, const TArray<int32>& Key) const
{
	for (int32 Depth = Key.Num() - 1; Depth >= 1; --Depth)
	{
		if (Key[Depth] == 0) { continue; }
		const int32* AboveCount = AboveSliceCounts.Find(SliceKeyString(Component, TArray<int32>(Key.GetData(), Depth)));
		return AboveCount != nullptr && Key[Depth] <= *AboveCount;
	}
	return false;
}

void FLayoutBuilder::PlaceDataNodesAndSlices()
{
	PlacePureDataNodes();
	if (!UsesBranchSlices()) { return; }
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
	if (IsPreserveMode() || Snapshot.CommentGroups.IsEmpty()) { return; }
	for (const FCommentGroupSnapshot& Group : Snapshot.CommentGroups)
	{
		TuckGroupIslands(Group);
	}
}

void FLayoutBuilder::TuckGroupIslands(const FCommentGroupSnapshot& Group)
{
	const TSet<int32> Members = CommentMemberNodes(Group);
	const FCommentIslands Found = CommentIslandsOf(Members);
	if (Found.Leader == INDEX_NONE) { return; }
	for (const int32 IslandIndex : Found.Islands)
	{
		if (IslandIndex == Found.Leader || !IsTuckableIsland(IslandIndex, Members)) { continue; }
		TuckIsland(IslandIndex, Found.Leader, Members);
	}
}

TSet<int32> FLayoutBuilder::CommentMemberNodes(const FCommentGroupSnapshot& Group) const
{
	TSet<int32> Members;
	for (const FNodeKey& Key : Group.Members)
	{
		if (const int32* NodeIndex = NodeByKey.Find(Key)) { Members.Add(*NodeIndex); }
	}
	return Members;
}

FCommentIslands FLayoutBuilder::CommentIslandsOf(const TSet<int32>& Members) const
{
	FCommentIslands Found;
	for (const int32 NodeIndex : Members)
	{
		const int32 ComponentIndex = Nodes[NodeIndex].Component;
		if (!Components.IsValidIndex(ComponentIndex)) { continue; }
		if (IsExecutionParticipant(Nodes[NodeIndex]))
		{
			Found.Leader = Found.Leader == INDEX_NONE ? ComponentIndex : FMath::Min(Found.Leader, ComponentIndex);
		}
		else
		{
			Found.Islands.AddUnique(ComponentIndex);
		}
	}
	Found.Islands.Sort();
	return Found;
}

bool FLayoutBuilder::IsTuckableIsland(const int32 IslandIndex, const TSet<int32>& Members) const
{
	const FComponentState& Island = Components[IslandIndex];
	if (Island.Nodes.IsEmpty() || !Island.Vertices.IsEmpty()) { return false; }
	const bool bHasNodeOutsideComment = Island.Nodes.ContainsByPredicate(
		[this, &Members](const int32 NodeIndex)
		{ return !Members.Contains(NodeIndex) || IsExecutionParticipant(Nodes[NodeIndex]); }
	);
	return !bHasNodeOutsideComment && !IsLinkedOutsideComponent(IslandIndex);
}

bool FLayoutBuilder::IsLinkedOutsideComponent(const int32 ComponentIndex) const
{
	return DataEdges.ContainsByPredicate(
		[this, ComponentIndex](const FDataEdgeState& Edge)
		{
			return (Nodes[Edge.SourceNode].Component == ComponentIndex)
				!= (Nodes[Edge.TargetNode].Component == ComponentIndex);
		}
	);
}

void FLayoutBuilder::TuckIsland(const int32 IslandIndex, const int32 Leader, const TSet<int32>& Members)
{
	const FComponentState& Host = Components[Leader];
	const TOptional<FRect> MemberBounds = HostMemberBounds(Host, Members);
	if (!MemberBounds.IsSet()) { return; }
	const TOptional<FVector2D> Delta = FirstFreeTuckDelta(Components[IslandIndex], Host, *MemberBounds, Members);
	if (Delta.IsSet()) { MergeIslandInto(IslandIndex, Leader, *Delta); }
}

FRect FLayoutBuilder::PlacedNodeRect(const int32 NodeIndex) const
{
	const FNodeState& Node = Nodes[NodeIndex];
	return FRect{
		Node.Position.X, Node.Position.Y, Node.Position.X + Node.Snapshot.Size.X, Node.Position.Y + Node.Snapshot.Size.Y
	};
}

TOptional<FRect> FLayoutBuilder::HostMemberBounds(const FComponentState& Host, const TSet<int32>& Members) const
{
	TOptional<FRect> Bounds;
	for (const int32 NodeIndex : Host.Nodes)
	{
		if (!Members.Contains(NodeIndex)) { continue; }
		Bounds = Bounds.IsSet() ? UnionRect(*Bounds, PlacedNodeRect(NodeIndex)) : PlacedNodeRect(NodeIndex);
	}
	return Bounds;
}

TOptional<FVector2D> FLayoutBuilder::FirstFreeTuckDelta(
	const FComponentState& Island, const FComponentState& Host, const FRect& MemberBounds, const TSet<int32>& Members
) const
{
	const double Cell = LayoutCell();
	const FRect IslandBounds = CalculateComponentBounds(Island);
	const double Height = IslandBounds.Bottom - IslandBounds.Top;
	const FVector2D Candidates[] = {
		{ SnapUp(MemberBounds.Left,         Cell), SnapUp(MemberBounds.Bottom + Cell,         Cell) },
		{ SnapUp(MemberBounds.Right + Cell, Cell), SnapUp(MemberBounds.Top,                   Cell) },
		{ SnapUp(MemberBounds.Left,         Cell), SnapDown(MemberBounds.Top - Cell - Height, Cell) },
	};
	for (const FVector2D& Candidate : Candidates)
	{
		const FVector2D Delta = Candidate - FVector2D{ IslandBounds.Left, IslandBounds.Top };
		const FRect Placed{ IslandBounds.Left + Delta.X,
							IslandBounds.Top + Delta.Y,
							IslandBounds.Right + Delta.X,
							IslandBounds.Bottom + Delta.Y };
		if (!IsTuckBlocked(Host, Members, MemberBounds, Placed)) { return Delta; }
	}
	return {};
}

bool FLayoutBuilder::IsTuckBlocked(
	const FComponentState& Host, const TSet<int32>& Members, const FRect& MemberBounds, const FRect& Placed
) const
{
	const FRect Enclosure = PadRect(UnionRect(MemberBounds, Placed), LayoutCell());
	const FRect Clearance = PadRect(Placed, LayoutCell());
	return Host.Nodes.ContainsByPredicate(
		[&](const int32 NodeIndex)
		{ return RectsOverlap(PlacedNodeRect(NodeIndex), Members.Contains(NodeIndex) ? Clearance : Enclosure); }
	);
}

void FLayoutBuilder::MergeIslandInto(const int32 IslandIndex, const int32 Leader, const FVector2D& Delta)
{
	FComponentState& Island = Components[IslandIndex];
	for (const int32 NodeIndex : Island.Nodes)
	{
		Nodes[NodeIndex].Position += Delta;
		Nodes[NodeIndex].Component = Leader;
	}
	Components[Leader].Nodes.Append(Island.Nodes);
	Island.Nodes.Reset();
}

void FLayoutBuilder::PackComponents()
{
	if (IsPreserveMode())
	{
		PackAuthoredComponents();
		return;
	}
	if (Settings.bAlignSubsectionBoundsToCell)
	{
		PackCellAlignedComponents();
		return;
	}
	PackAnchoredComponents();
}

double FLayoutBuilder::ComponentBandGap() const
{ return SnapUp(FMath::Max(Settings.ComponentSpacing.Y, LayoutCell()), LayoutCell()); }

void FLayoutBuilder::PackAuthoredComponents()
{
	const double BandGap = ComponentBandGap();
	TOptional<double> PreviousBandBottom;
	for (FComponentState& Component : Components)
	{
		const FRect Bounds = CalculateComponentBounds(Component);
		const FVector2D Offset = AuthoredComponentOffset(Component, Bounds, PreviousBandBottom, BandGap);
		OffsetComponent(Component, Offset);
		PreviousBandBottom = Bounds.Bottom + Offset.Y;
	}
}

FVector2D FLayoutBuilder::AuthoredComponentOffset(
	const FComponentState& Component, const FRect& Bounds, const TOptional<double> PreviousBandBottom, const double BandGap
) const
{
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
		Offset.Y = PreviousBandBottom.IsSet() ? *PreviousBandBottom + BandGap - Bounds.Top : -Bounds.Top;
	}
	if (!PreviousBandBottom.IsSet()) { return Offset; }
	const double ShiftedTop = Bounds.Top + Offset.Y;
	if (ShiftedTop < *PreviousBandBottom + BandGap)
	{
		Offset.Y += SnapUp(*PreviousBandBottom + BandGap - ShiftedTop, LayoutCell());
	}
	return Offset;
}

bool FLayoutBuilder::IsUnwiredComponent(const FComponentState& Component) const
{
	if (Component.Nodes.IsEmpty()) { return false; }
	return Algo::NoneOf(Component.Nodes, [this](const int32 NodeIndex) { return HasAnyWire(Nodes[NodeIndex]); });
}

void FLayoutBuilder::PackCellAlignedComponents()
{
	const double BandGap = ComponentBandGap();
	const bool bShareRow = UsesDocumentRule(EDocumentRule::UnwiredNodesShareRow);
	const double RowGap = SnapUp(LayoutCell() + 2.0 * Settings.CommentPadding, LayoutCell());
	FCellPackState State;
	for (FComponentState& Component : Components)
	{
		if (IsEmptyComponent(Component)) { continue; }
		const FRect Bounds = CalculateComponentBounds(Component);
		const bool bUnwired = bShareRow && IsUnwiredComponent(Component);
		if (bUnwired && FitsOpenUnwiredRow(State, Bounds, RowGap))
		{
			PlaceInOpenUnwiredRow(Component, Bounds, RowGap, State);
			continue;
		}
		PlaceNewCellBand(Component, Bounds, BandGap, State);
		State.bRowOpen = bUnwired;
	}
}

bool FLayoutBuilder::FitsOpenUnwiredRow(const FCellPackState& State, const FRect& Bounds, const double RowGap) const
{
	const double Width = Bounds.Right - Bounds.Left;
	const double RowLimit = FMath::Max(State.DocumentRight, MinimumSharedRowWidthCells * LayoutCell());
	return State.bRowOpen && State.RowRight + RowGap + Width <= RowLimit;
}

void FLayoutBuilder::PlaceInOpenUnwiredRow(
	FComponentState& Component, const FRect& Bounds, const double RowGap, FCellPackState& State
)
{
	const double Left = SnapUp(State.RowRight + RowGap, LayoutCell());
	const FVector2D Offset{ Left - Bounds.Left, State.RowTop - Bounds.Top };
	OffsetComponent(Component, Offset);
	State.RowRight = Bounds.Right + Offset.X;
	State.PreviousBandBottom = FMath::Max(State.PreviousBandBottom, Bounds.Bottom + Offset.Y);
}

void FLayoutBuilder::PlaceNewCellBand(FComponentState& Component, const FRect& Bounds, const double BandGap, FCellPackState& State)
{
	double Top = CellBandTop(State, BandGap);
	if (Settings.bAnchorNodeOnCell && Component.AnchorNode != INDEX_NONE)
	{
		const double AnchorFromTop = Nodes[Component.AnchorNode].Position.Y - Bounds.Top;
		Top = SnapUp(Top + AnchorFromTop, LayoutCell()) - AnchorFromTop;
	}
	const FVector2D Offset{ -Bounds.Left, Top - Bounds.Top };
	OffsetComponent(Component, Offset);
	State.PreviousBandBottom = Bounds.Bottom + Offset.Y;
	State.DocumentRight = FMath::Max(State.DocumentRight, Bounds.Right + Offset.X);
	State.bHasPreviousBand = true;
	State.RowTop = Top;
	State.RowRight = Bounds.Right + Offset.X;
}

double FLayoutBuilder::CellBandTop(const FCellPackState& State, const double BandGap) const
{
	if (!State.bHasPreviousBand) { return 0.0; }
	if (Settings.EventGroupMinGapCells > 0)
	{
		const double MinimumGap = LayoutCell() * static_cast<double>(Settings.EventGroupMinGapCells);
		return SnapUp(State.PreviousBandBottom + MinimumGap, BandGap);
	}
	return SnapUp(State.PreviousBandBottom + BandGap, LayoutCell());
}

void FLayoutBuilder::PackAnchoredComponents()
{
	const double BandGap = ComponentBandGap();
	TOptional<double> PreviousBandBottom;
	for (FComponentState& Component : Components)
	{
		if (IsEmptyComponent(Component)) { continue; }
		const FRect Bounds = CalculateComponentBounds(Component);
		const FVector2D AnchorPosition = Component.AnchorNode != INDEX_NONE ? Nodes[Component.AnchorNode].Position
																			: FVector2D{ Bounds.Left, Bounds.Top };
		const double BoundsTopFromAnchor = Bounds.Top - AnchorPosition.Y;
		const double AnchorY =
			PreviousBandBottom.IsSet() ? SnapUp(*PreviousBandBottom + BandGap - BoundsTopFromAnchor, BandGap) : 0.0;
		const FVector2D Offset{ -AnchorPosition.X, AnchorY - AnchorPosition.Y };
		OffsetComponent(Component, Offset);
		PreviousBandBottom = Bounds.Bottom + Offset.Y;
	}
}

void FLayoutBuilder::ShiftSubsectionsForDataFlow()
{
	if (!UsesDocumentRule(EDocumentRule::ShiftSubsectionsForDataFlow) || Components.Num() < 2) { return; }
	const TArray<FDataFlowRequirement> Requirements = CollectDataFlowConstraints();
	if (Requirements.IsEmpty()) { return; }
	TArray<FShiftConstraint> Constraints;
	Algo::Transform(Requirements, Constraints, &FDataFlowRequirement::Constraint);
	const FShiftSolution Solved = SolveShiftConstraints(Constraints, Components.Num(), LayoutCell());
	if (Solved.State == EShiftSolveState::NotSettled)
	{
		ReportUnsettledDataFlowShift();
		return;
	}
	for (const int32 DroppedIndex : Solved.Dropped)
	{
		ReportDroppedDataFlowConstraint(Requirements[DroppedIndex]);
	}
	ApplyDataFlowShifts(Requirements, Solved);
}

void FLayoutBuilder::ApplyDataFlowShifts(const TConstArrayView<FDataFlowRequirement> Requirements, const FShiftSolution& Solved)
{
	for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
	{
		const double Shift = Solved.Shifts[ComponentIndex];
		if (Shift <= 0.0) { continue; }
		const int32 Reason = Solved.Binding[ComponentIndex];
		if (Reason != INDEX_NONE) { ReportDataFlowShift(ComponentIndex, Shift, Requirements[Reason]); }
		OffsetComponent(Components[ComponentIndex], FVector2D{ Shift, 0.0 });
	}
}

void FLayoutBuilder::ReportDroppedDataFlowConstraint(const FDataFlowRequirement& Dropped)
{
	AddDiagnostic(
		EDiagnosticSeverity::Information,
		EDiagnosticCode::DataFlowShiftConstraintDropped,
		Nodes[Dropped.TargetNode].Snapshot.Key.Value,
		FString::Printf(
			TEXT("Data-flow shift skipped: '%s' reading '%s' would close a cycle between subsections."),
			*Nodes[Dropped.TargetNode].Snapshot.Key.Value,
			*Nodes[Dropped.SourceNode].Snapshot.Key.Value
		)
	);
}

void FLayoutBuilder::ReportUnsettledDataFlowShift()
{
	AddDiagnostic(
		EDiagnosticSeverity::Warning,
		EDiagnosticCode::DataFlowShiftNotSettled,
		TEXT("<subsections>"),
		TEXT("Data-flow shifts did not settle within the pass limit; subsections were left unshifted.")
	);
}

TArray<FDataFlowRequirement> FLayoutBuilder::CollectDataFlowConstraints() const
{
	const TArray<TArray<int32>> Binders = BoundEventBinders();
	TArray<FDataFlowRequirement> Requirements;
	for (const FDataEdgeState& Edge : DataEdges)
	{
		const int32 SourceComponent = Nodes[Edge.SourceNode].Component;
		const int32 TargetComponent = Nodes[Edge.TargetNode].Component;
		if (!Components.IsValidIndex(SourceComponent) || !Components.IsValidIndex(TargetComponent)
			|| SourceComponent == TargetComponent)
		{
			continue;
		}
		if (!Settings.bBoundEventsBeforeBinder && IsBoundEventEdge(Edge)) { continue; }
		if (Settings.bBoundEventsFollowBinder && IsBoundEventEdge(Edge)
			&& HangsUnderBinder(Binders, SourceComponent, TargetComponent))
		{
			Requirements.Add(BinderRequirement(Edge));
			continue;
		}
		Requirements.Add(ForwardRequirement(Edge));
	}
	return Requirements;
}

TArray<TArray<int32>> FLayoutBuilder::BoundEventBinders() const
{
	TArray<TArray<int32>> Binders;
	Binders.SetNum(Components.Num());
	if (!Settings.bBoundEventsFollowBinder) { return Binders; }
	for (const FDataEdgeState& Edge : DataEdges)
	{
		if (IsBoundEventEdge(Edge))
		{
			Binders[Nodes[Edge.SourceNode].Component].AddUnique(Nodes[Edge.TargetNode].Component);
		}
	}
	return Binders;
}

bool FLayoutBuilder::HangsUnderBinder(const TArray<TArray<int32>>& Binders, const int32 Event, const int32 Binder)
{
	if (Event <= Binder) { return false; }
	for (int32 Between = Binder + 1; Between < Event; ++Between)
	{
		if (!Binders[Between].Contains(Binder)) { return false; }
	}
	return true;
}

FDataFlowRequirement FLayoutBuilder::BinderRequirement(const FDataEdgeState& Edge) const
{
	const FNodeState& Source = Nodes[Edge.SourceNode];
	const FNodeState& Target = Nodes[Edge.TargetNode];
	const double Distance = Target.Position.X - LayoutCell() - (Source.Position.X + Source.Snapshot.Size.X);
	const FShiftConstraint Constraint{ Target.Component, Source.Component, Distance };
	return FDataFlowRequirement{ Constraint, Edge.TargetNode, Edge.SourceNode };
}

FDataFlowRequirement FLayoutBuilder::ForwardRequirement(const FDataEdgeState& Edge) const
{
	const FNodeState& Source = Nodes[Edge.SourceNode];
	const FNodeState& Target = Nodes[Edge.TargetNode];
	const double Distance = Source.Position.X + Source.Snapshot.Size.X + LayoutCell() - Target.Position.X;
	const FShiftConstraint Constraint{ Source.Component, Target.Component, Distance };
	return FDataFlowRequirement{ Constraint, Edge.SourceNode, Edge.TargetNode };
}

void FLayoutBuilder::ReportDataFlowShift(const int32 ComponentIndex, const double Shift, const FDataFlowRequirement& Reason)
{
	const FComponentState& Component = Components[ComponentIndex];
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
			Shift,
			*Nodes[Reason.TargetNode].Snapshot.Key.Value,
			*Nodes[Reason.SourceNode].Snapshot.Key.Value,
			Reason.Constraint.Source
		)
	);
}

void FLayoutBuilder::BuildResult()
{
	AddPlannedNodes();
	if (UsesDocumentRule(EDocumentRule::ColumnEdgeRouteWaypoints)) { AddPlannedColumns(); }
	AddExecutionRoutes();
	if (UsesDataVirtualChains()) { AddDataRoutes(); }
	Plan.Diagnostics.Sort(
		[](const FLayoutDiagnostic& A, const FLayoutDiagnostic& B)
		{
			if (A.Severity != B.Severity) { return A.Severity < B.Severity; }
			if (A.Code != B.Code) { return A.Code < B.Code; }
			if (!StableEqual(A.SubjectKey, B.SubjectKey)) { return StableLess(A.SubjectKey, B.SubjectKey); }
			return StableLess(A.Message, B.Message);
		}
	);
	RecordPlanCounts();
}

void FLayoutBuilder::AddPlannedNodes()
{
	for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
	{
		const FNodeState& Node = Nodes[NodeIndex];
		FPlannedNodePosition& Planned = Plan.Nodes.Add_GetRef(
			FPlannedNodePosition{ Node.Snapshot.Key, Node.Position, Node.Component, Node.Rank, Node.Order }
		);
		const int32 SliceOwner = UsesBranchSlices() ? ResolveSliceOwner(NodeIndex) : INDEX_NONE;
		if (SliceOwner != INDEX_NONE) { Planned.SliceKey = Nodes[SliceOwner].SliceKey; }
		if (Node.Snapshot.bHasOriginalPosition)
		{
			Plan.Statistics.TotalNodeDisplacement += (Node.Position - Node.Snapshot.OriginalPosition).Size();
		}
	}
}

void FLayoutBuilder::AddPlannedColumns()
{
	for (int32 ComponentIndex = 0; ComponentIndex < Components.Num(); ++ComponentIndex)
	{
		for (int32 Rank = 0; Rank < Components[ComponentIndex].Layers.Num(); ++Rank)
		{
			if (const TOptional<FPlannedColumn> Column = PlannedColumnOf(ComponentIndex, Rank))
			{
				Plan.Columns.Add(*Column);
			}
		}
	}
}

TOptional<FPlannedColumn> FLayoutBuilder::PlannedColumnOf(const int32 ComponentIndex, const int32 Rank) const
{
	FPlannedColumn Column;
	Column.ComponentIndex = ComponentIndex;
	Column.Rank = Rank;
	bool bHasNode = false;
	for (const int32 VertexIndex : Components[ComponentIndex].Layers[Rank])
	{
		const FVertexState& Vertex = Vertices[VertexIndex];
		if (Vertex.bVirtual) { continue; }
		Column.Left = bHasNode ? FMath::Min(Column.Left, Vertex.Position.X) : Vertex.Position.X;
		Column.Right = bHasNode ? FMath::Max(Column.Right, Vertex.Position.X + Vertex.Size.X)
								: Vertex.Position.X + Vertex.Size.X;
		bHasNode = true;
	}
	if (!bHasNode) { return {}; }
	return Column;
}

void FLayoutBuilder::AddExecutionRoutes()
{
	for (const FExecutionEdgeState& Edge : ExecutionEdges)
	{
		FPlannedEdgeRoute Route = ExecutionRouteOf(Edge);
		if (!Route.Waypoints.IsEmpty()) { Plan.ExecutionRoutes.Add(MoveTemp(Route)); }
	}
}

FPlannedEdgeRoute FLayoutBuilder::ExecutionRouteOf(const FExecutionEdgeState& Edge) const
{
	const bool bColumnEdges = UsesDocumentRule(EDocumentRule::ColumnEdgeRouteWaypoints);
	FPlannedEdgeRoute Route;
	Route.Edge = Edge.Snapshot.Key;
	for (int32 ChainIndex = 1; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
	{
		const FVertexState& Virtual = Vertices[Edge.Chain[ChainIndex]];
		Route.Waypoints.Add(Virtual.Position);
		if (!bColumnEdges) { continue; }
		const double ColumnWidth = RealColumnWidth(Virtual);
		if (ColumnWidth > 0.0)
		{
			Route.Waypoints.Add(FVector2D{ Virtual.Position.X + ColumnWidth, Virtual.Position.Y });
		}
	}
	return Route;
}

double FLayoutBuilder::RealColumnWidth(const FVertexState& Virtual) const
{
	double ColumnWidth = 0.0;
	for (const int32 VertexIndex : Components[Virtual.Component].Layers[Virtual.Rank])
	{
		if (!Vertices[VertexIndex].bVirtual) { ColumnWidth = FMath::Max(ColumnWidth, Vertices[VertexIndex].Size.X); }
	}
	return ColumnWidth;
}

void FLayoutBuilder::AddDataRoutes()
{
	for (const FDataEdgeState& Edge : DataEdges)
	{
		if (Edge.Chain.Num() < 3) { continue; }
		FPlannedEdgeRoute Route;
		Route.Edge = Edge.Snapshot.Key;
		for (int32 ChainIndex = 1; ChainIndex + 1 < Edge.Chain.Num(); ++ChainIndex)
		{
			const FVertexState& Virtual = Vertices[Edge.Chain[ChainIndex]];
			Route.Waypoints.Add(Virtual.Position + Virtual.Size * 0.5);
		}
		Plan.DataRoutes.Add(MoveTemp(Route));
	}
}

void FLayoutBuilder::RecordPlanCounts()
{
	Plan.Statistics.AcceptedNodeCount = Nodes.Num();
	Plan.Statistics.AcceptedExecutionEdgeCount = ExecutionEdges.Num();
	Plan.Statistics.AcceptedDataEdgeCount = DataEdges.Num();
	Plan.Statistics.ComponentCount = Components.Num();
	for (const FComponentState& Component : Components)
	{
		Plan.Statistics.AuthoredComponentCount += Component.bHasAuthoredAnchor ? 1 : 0;
	}
}

ELayoutCellCheck FLayoutBuilder::CheckLayoutCell()
{
	const double Cell = Settings.LayoutCellSize;
	if (FMath::IsFinite(Cell) && Cell > 0.0) { return ELayoutCellCheck::Valid; }
	AddDiagnostic(
		EDiagnosticSeverity::Error,
		EDiagnosticCode::InvalidLayoutCell,
		TEXT("<settings>"),
		FString::Printf(TEXT("Layout cell size %f is not a positive finite number; no layout was planned."), Cell)
	);
	return ELayoutCellCheck::Rejected;
}

FLayoutPlan FLayoutBuilder::Build()
{
	if (CheckLayoutCell() == ELayoutCellCheck::Rejected) { return MoveTemp(Plan); }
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

bool ProviderTieLess(const FProviderTieKey& Left, const FProviderTieKey& Right)
{
	if (Left.AuthoredY.IsSet() != Right.AuthoredY.IsSet()) { return Left.AuthoredY.IsSet(); }
	if (Left.AuthoredY.IsSet() && *Left.AuthoredY != *Right.AuthoredY) { return *Left.AuthoredY < *Right.AuthoredY; }
	return Left.StableKey.Compare(Right.StableKey, ESearchCase::CaseSensitive) < 0;
}

FShiftSolution SolveShiftConstraints(const TConstArrayView<FShiftConstraint> Constraints, const int32 GroupCount, const double Cell)
{
	const TArray<TBitArray<>> Reaches =
		Private::GroupReachability(Private::ShiftConstraintSuccessors(Constraints, GroupCount));
	FShiftSolution Solution;
	Solution.Shifts.Init(0.0, GroupCount);
	Solution.Binding.Init(INDEX_NONE, GroupCount);
	for (int32 Index = 0; Index < Constraints.Num(); ++Index)
	{
		if (Private::ShiftConstraintUse(Constraints[Index], Reaches) == Private::EShiftConstraintUse::SkipClosesCycle)
		{
			Solution.Dropped.Add(Index);
		}
	}
	// WHY: a chain through every group needs GroupCount - 1 changing passes and one pass that changes nothing.
	const int32 PassLimit = GroupCount + 1;
	for (int32 Pass = 0; Pass < PassLimit && Solution.State == EShiftSolveState::NotSettled; ++Pass)
	{
		if (Private::RelaxShiftConstraints(Constraints, Reaches, Cell, Solution) == Private::EShiftRelax::Settled)
		{
			Solution.State = EShiftSolveState::Settled;
		}
	}
	return Solution;
}

int64 CountLayerCrossings(const TConstArrayView<FLayerSegment> Segments)
{
	TArray<Private::FCrossingSegment> Keyed;
	Keyed.Reserve(Segments.Num());
	for (int32 Index = 0; Index < Segments.Num(); ++Index)
	{
		const FLayerSegment& Segment = Segments[Index];
		Keyed.Add(
			Private::FCrossingSegment{
				Private::CrossingEndpointKey(Segment.SourceOrder, Segment.SourcePort),
				Private::CrossingEndpointKey(Segment.TargetOrder, Segment.TargetPort),
				Index,
			}
		);
	}
	Keyed.Sort(&Private::CrossingSegmentLess);
	return Private::CountSortedSegmentCrossings(Keyed);
}

int32 ResolveEntryPointPriority(const EEntryPointKind Kind, const FStringView MemberName)
{
	if (Kind == EEntryPointKind::FunctionEntry) { return EntryPointPriority::FunctionEntry; }
	if (Kind != EEntryPointKind::OverrideEvent) { return EntryPointPriority::Event; }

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
