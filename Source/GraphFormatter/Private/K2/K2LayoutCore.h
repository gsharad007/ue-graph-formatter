/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/Vector2D.h"
#include "Misc/Crc.h"
#include "Misc/Optional.h"
#include "Templates/UnrealTemplate.h"

namespace GraphFormatter::K2Layout
{
template<typename TagType>
struct TStableKey
{
	FString Value;

	TStableKey() = default;
	explicit TStableKey(FString InValue)
		: Value(MoveTemp(InValue))
	{
	}

	[[nodiscard]]
	bool IsValid() const noexcept
	{ return !Value.IsEmpty(); }
	[[nodiscard]]
	friend bool operator==(const TStableKey& A, const TStableKey& B) noexcept
	{ return A.Value.Equals(B.Value, ESearchCase::CaseSensitive); }
	[[nodiscard]]
	friend bool operator<(const TStableKey& A, const TStableKey& B) noexcept
	{ return A.Value.Compare(B.Value, ESearchCase::CaseSensitive) < 0; }
	[[nodiscard]]
	friend uint32 GetTypeHash(const TStableKey& Key) noexcept
	{ return FCrc::StrCrc32(*Key.Value); }
};

struct FNodeKeyTag;
struct FPortKeyTag;
struct FEdgeKeyTag;

using FNodeKey = TStableKey<FNodeKeyTag>;
using FPortKey = TStableKey<FPortKeyTag>;
using FEdgeKey = TStableKey<FEdgeKeyTag>;

enum class EPortDirection : uint8
{
	Input,
	Output,
};

enum class EPortKind : uint8
{
	Execution,
	Data,
};

struct FPortSnapshot
{
	FPortKey Key;
	EPortDirection Direction{ EPortDirection::Input };
	EPortKind Kind{ EPortKind::Data };
	FVector2D Offset{ FVector2D::ZeroVector };
	int32 SemanticOrder{ 0 };
	bool bPreferredExecutionPort{ false };
	bool bSelfTarget{ false };
	bool bDelegate{ false };
};

enum class EEntryPointKind : uint8
{
	None,
	FunctionEntry,
	OverrideEvent,
	CustomEvent,
	Other,
};

namespace EntryPointPriority
{
inline constexpr int32 FunctionEntry = 0;
inline constexpr int32 Initialize = 100;
inline constexpr int32 BeginPlay = 200;
inline constexpr int32 Tick = 300;
inline constexpr int32 Event = 400;
inline constexpr int32 End = 900;
} // namespace EntryPointPriority

struct FNodeSnapshot
{
	FNodeKey Key;
	FVector2D Size{
		FVector2D{ 1.0, 1.0 }
	};
	TArray<FPortSnapshot> Ports;
	bool bIsPure{ false };
	FVector2D OriginalPosition{ FVector2D::ZeroVector };
	bool bHasOriginalPosition{ false };
	int32 SubsectionPriority{ EntryPointPriority::Event };
	FString EntryName;
};

struct FPortReference
{
	FNodeKey Node;
	FPortKey Port;
};

struct FExecutionEdgeSnapshot
{
	FEdgeKey Key;
	FPortReference Source;
	FPortReference Target;
	int32 BranchOrder{ INDEX_NONE };
	bool bPreferredAlignment{ false };
};

struct FDataEdgeSnapshot
{
	FEdgeKey Key;
	FPortReference Source;
	FPortReference Target;
};

struct FCommentGroupSnapshot
{
	TArray<FNodeKey> Members;
};

struct FGraphSnapshot
{
	TArray<FNodeSnapshot> Nodes;
	TArray<FExecutionEdgeSnapshot> ExecutionEdges;
	TArray<FDataEdgeSnapshot> DataEdges;
	TArray<FCommentGroupSnapshot> CommentGroups;
};

enum class EGridPolicy : uint8
{
	None,
	NodeGrid,
	HybridExecution,
};

enum class ELayoutMode : uint8
{
	PreserveAuthored,
	Reflow,
};

enum class EBranchSlicePacking : uint8
{
	WholeSlice,
	ColumnsAndWires,
	Columns,
};

enum class EOrderGroupsByDataFlow : uint8
{
	Off,
	ProviderAboveReader,
	ReadersFollowProvider,
};

struct FLayoutSettings
{
	double HorizontalSpacing{ 192.0 };
	double VerticalSpacing{ 96.0 };
	double BranchSpacing{ 96.0 };
	double PureNodeHorizontalSpacing{ 112.0 };
	double PureNodeVerticalSpacing{ 48.0 };
	double CollisionClearance{ 32.0 };
	FVector2D ComponentSpacing{
		FVector2D{ 320.0, 224.0 }
	};
	double ComponentRowWidth{ 4096.0 };
	FVector2D GridSize{
		FVector2D{ 16.0, 16.0 }
	};
	double LayoutCellSize{ 128.0 };
	int32 OrderingSweeps{ 12 };
	int32 AdjacentSwapPasses{ 4 };
	int32 AdjacentSwapEvaluationBudget{ 2048 };
	EGridPolicy GridPolicy{ EGridPolicy::HybridExecution };
	ELayoutMode LayoutMode{ ELayoutMode::PreserveAuthored };

	bool bOrderSubsectionsByLifecycle{ false };
	bool bAlignSubsectionBoundsToCell{ false };
	bool bAnchorNodeOnCell{ false };
	bool bStackInputsBelowReader{ false };
	int32 BranchPathGapCells{ 0 };
	bool bBranchSlicesClearOverlapOnly{ false };
	double CommentPadding{ 0.0 };
	bool bJoinLanesTowardSpine{ false };
	bool bFloatingStartsBesideReader{ false };
	bool bRankLoopBodies{ false };
	bool bBranchSlicesMoveTowardSpine{ false };
	EBranchSlicePacking BranchSlicePacking{ EBranchSlicePacking::WholeSlice };

	EOrderGroupsByDataFlow OrderGroupsByDataFlow{ EOrderGroupsByDataFlow::Off };
	bool bStackFootprintAnchors{ false };
	bool bBoundEventsFollowBinder{ false };
	bool bBoundEventsBeforeBinder{ false };
	bool bSharedInputsAtFork{ false };
	bool bUnwiredNodesShareRow{ false };
	bool bAuthoredRootOrder{ false };
	bool bSharedArmMajoritySide{ false };
	int32 EventGroupMinGapCells{ 0 };
	bool bColumnEdgeRouteWaypoints{ false };
	bool bEventGroupDataFlowShiftsRight{ false };
	bool bDataVirtualChains{ false };
	double DataLaneRowSpacing{ 0.0 };
};

enum class EDiagnosticSeverity : uint8
{
	Information,
	Warning,
	Error,
};

enum class EDiagnosticCode : uint8
{
	EmptyStableKey,
	DuplicateStableKey,
	InvalidNodeGeometry,
	MissingEndpointNode,
	MissingEndpointPort,
	EndpointPortMismatch,
	PureNodeHasExecutionEdge,
	ExecutionCycleCondensed,
	ContradictoryBranchOrder,
	OrderingBudgetExhausted,
	AlignmentRejectedCrossings,
	PureDataCycleFallback,
	SubsectionShiftedForDataFlow,
	InvalidLayoutCell,
	DataFlowShiftNotSettled,
	DataFlowShiftConstraintDropped,
};

struct FLayoutDiagnostic
{
	EDiagnosticSeverity Severity{ EDiagnosticSeverity::Information };
	EDiagnosticCode Code{ EDiagnosticCode::EmptyStableKey };
	FString SubjectKey;
	FString Message;
};

struct FPlannedNodePosition
{
	FNodeKey Node;
	FVector2D Position{ FVector2D::ZeroVector };
	int32 ComponentIndex{ INDEX_NONE };
	int32 ExecutionRank{ INDEX_NONE };
	int32 OrderInRank{ INDEX_NONE };
	TArray<int32> SliceKey;
};

struct FPlannedEdgeRoute
{
	FEdgeKey Edge;
	TArray<FVector2D> Waypoints;
};

struct FPlannedColumn
{
	int32 ComponentIndex{ INDEX_NONE };
	int32 Rank{ INDEX_NONE };
	double Left{ 0.0 };
	double Right{ 0.0 };
};

struct FLayoutStatistics
{
	int32 AcceptedNodeCount{ 0 };
	int32 AcceptedExecutionEdgeCount{ 0 };
	int32 AcceptedDataEdgeCount{ 0 };
	int32 ComponentCount{ 0 };
	int32 CondensedExecutionCycleCount{ 0 };
	int32 VirtualNodeCount{ 0 };
	int64 InitialExecutionCrossings{ 0 };
	int64 FinalExecutionCrossings{ 0 };
	int32 AuthoredComponentCount{ 0 };
	double TotalNodeDisplacement{ 0.0 };
	int32 DataVirtualNodeCount{ 0 };
};

struct FLayoutPlan
{
	TArray<FPlannedNodePosition> Nodes;
	TArray<FPlannedEdgeRoute> ExecutionRoutes;
	TArray<FPlannedEdgeRoute> DataRoutes;
	TArray<FPlannedColumn> Columns;
	TArray<FLayoutDiagnostic> Diagnostics;
	FLayoutStatistics Statistics;

	[[nodiscard]]
	bool HasErrors() const noexcept;
};

template<typename FItem, typename FStableKeyOf>
[[nodiscard]]
bool AuthoredPlacementLess(const FItem& Left, const FItem& Right, const FStableKeyOf& StableKeyOf)
{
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
	return StableKeyOf(Left).Compare(StableKeyOf(Right), ESearchCase::CaseSensitive) < 0;
}

struct FProviderTieKey
{
	FStringView StableKey;
	TOptional<double> AuthoredY;
};

[[nodiscard]]
bool ProviderTieLess(const FProviderTieKey& Left, const FProviderTieKey& Right);

struct FShiftConstraint
{
	int32 Source{ INDEX_NONE };
	int32 Target{ INDEX_NONE };
	double Distance{ 0.0 };
};

enum class EShiftSolveState : uint8
{
	Settled,
	NotSettled,
};

struct FShiftSolution
{
	TArray<double> Shifts;
	TArray<int32> Binding;
	// Indices of constraints skipped because they close a cycle; the result does not satisfy them.
	TArray<int32> Dropped;
	EShiftSolveState State{ EShiftSolveState::NotSettled };
};

[[nodiscard]]
FShiftSolution SolveShiftConstraints(TConstArrayView<FShiftConstraint> Constraints, int32 GroupCount, double Cell);

struct FLayerSegment
{
	int32 SourceOrder{ 0 };
	int32 SourcePort{ 0 };
	int32 TargetOrder{ 0 };
	int32 TargetPort{ 0 };
};

[[nodiscard]]
int64 CountLayerCrossings(TConstArrayView<FLayerSegment> Segments);

[[nodiscard]]
int32 ResolveEntryPointPriority(EEntryPointKind Kind, FStringView MemberName);

[[nodiscard]]
double ResolveMajorGridAlignedCellSize(double RequestedCellSize, double FineGridSize, double MajorRulePeriod);

[[nodiscard]]
FLayoutPlan BuildLayout(const FGraphSnapshot& Snapshot, const FLayoutSettings& Settings = {});
} // namespace GraphFormatter::K2Layout
