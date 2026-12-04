/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/Vector2D.h"
#include "Misc/Crc.h"
#include "Templates/UnrealTemplate.h"

namespace GraphFormatter::K2Layout
{
/**
 * Stable keys are the only identity and tie-break information consumed by the layout core.
 * Callers should derive them from persistent graph and pin identifiers, never pointer values.
 */
struct FNodeKey
{
	FString Value;

	FNodeKey() = default;
	explicit FNodeKey(FString InValue)
		: Value(MoveTemp(InValue))
	{
	}

	[[nodiscard]]
	bool IsValid() const noexcept
	{ return !Value.IsEmpty(); }
	[[nodiscard]]
	friend bool operator==(const FNodeKey& A, const FNodeKey& B) noexcept
	{ return A.Value == B.Value; }
	[[nodiscard]]
	friend uint32 GetTypeHash(const FNodeKey& Key) noexcept
	{ return FCrc::StrCrc32(*Key.Value); }
};

struct FPortKey
{
	FString Value;

	FPortKey() = default;
	explicit FPortKey(FString InValue)
		: Value(MoveTemp(InValue))
	{
	}

	[[nodiscard]]
	bool IsValid() const noexcept
	{ return !Value.IsEmpty(); }
	[[nodiscard]]
	friend bool operator==(const FPortKey& A, const FPortKey& B) noexcept
	{ return A.Value == B.Value; }
	[[nodiscard]]
	friend uint32 GetTypeHash(const FPortKey& Key) noexcept
	{ return FCrc::StrCrc32(*Key.Value); }
};

struct FEdgeKey
{
	FString Value;

	FEdgeKey() = default;
	explicit FEdgeKey(FString InValue)
		: Value(MoveTemp(InValue))
	{
	}

	[[nodiscard]]
	bool IsValid() const noexcept
	{ return !Value.IsEmpty(); }
	[[nodiscard]]
	friend bool operator==(const FEdgeKey& A, const FEdgeKey& B) noexcept
	{ return A.Value == B.Value; }
	[[nodiscard]]
	friend uint32 GetTypeHash(const FEdgeKey& Key) noexcept
	{ return FCrc::StrCrc32(*Key.Value); }
};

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
	// The node's Target input (UEdGraphSchema_K2::PN_Self). Inputs feeding it are placed above the node.
	bool bSelfTarget{ false };
	// A delegate pin, such as the output of a custom event that a Bind node reads.
	bool bDelegate{ false };
};

/** Kind of execution entry point a node represents, as classified by the graph adapter. */
enum class EEntryPointKind : uint8
{
	None,
	FunctionEntry,
	/** An override of a native or parent event, identified by its member name. */
	OverrideEvent,
	CustomEvent,
	/** Input, delegate-bound, component-bound, or other event-like roots. */
	Other,
};

/** Lifecycle bands for subsection ordering. Lower values are laid out first (higher on the canvas). */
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
	/** Authored graph-space position. Ignored unless bHasOriginalPosition is true. */
	FVector2D OriginalPosition{ FVector2D::ZeroVector };
	bool bHasOriginalPosition{ false };
	/** Lifecycle band used when this node roots a subsection; see ResolveEntryPointPriority. */
	int32 SubsectionPriority{ EntryPointPriority::Event };
	/**
	 * Readable name of the entry this node roots (event or function name), if any. Reflow orders
	 * same-band subsections by it before the stable key; authored positions are never consulted.
	 */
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

/** Nodes one comment groups, captured before planning. Reflow reads their subsections consecutively. */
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
	/** Do not quantize positions. */
	None,
	/** Snap every node top-left. Exact execution-pin alignment may be lost. */
	NodeGrid,
	/** Snap rank columns and alignment-block anchors, preserving exact execution-pin offsets within a block. */
	HybridExecution,
};

enum class ELayoutMode : uint8
{
	/** Improve an authored layout while retaining event-paragraph anchors and reading order. */
	PreserveAuthored,
	/** Reconstruct execution subsections and stack them vertically without authored-position constraints. */
	Reflow,
};

struct FLayoutSettings
{
	double HorizontalSpacing{ 192.0 };
	double VerticalSpacing{ 96.0 };
	/** Additional clearance between ordered sibling execution branches emitted by the same source node. */
	double BranchSpacing{ 96.0 };
	double PureNodeHorizontalSpacing{ 112.0 };
	double PureNodeVerticalSpacing{ 48.0 };
	double CollisionClearance{ 32.0 };
	FVector2D ComponentSpacing{
		FVector2D{ 320.0, 224.0 }
	};
	/** Retained for source compatibility; canonical subsection packing does not wrap horizontally. */
	double ComponentRowWidth{ 4096.0 };
	FVector2D GridSize{
		FVector2D{ 16.0, 16.0 }
	};
	/** Coarse Blueprint canvas cell used for paragraph bands, statement columns, and minimum gutters. */
	double LayoutCellSize{ 128.0 };
	int32 OrderingSweeps{ 12 };
	int32 AdjacentSwapPasses{ 4 };
	/** Deterministic cap on expensive local crossing evaluations for interactive editor latency. */
	int32 AdjacentSwapEvaluationBudget{ 2048 };
	EGridPolicy GridPolicy{ EGridPolicy::HybridExecution };
	ELayoutMode LayoutMode{ ELayoutMode::PreserveAuthored };

	// Document rules. Each applies to ELayoutMode::Reflow only and is off by default; see
	// Docs/DOCUMENT_LAYOUT_RULES.md.

	/** Order execution subsections by their roots' SubsectionPriority before authored order. */
	bool bOrderSubsectionsByLifecycle{ false };
	/** Snap every subsection's complete bounds top-left to the layout cell; the first starts at (0, 0). */
	bool bAlignSubsectionBoundsToCell{ false };
	/**
	 * Stack pure inputs below their consumer, left-aligned with it, in pin order: grid rows starting
	 * one grid line below the node, inputs a microgrid apart, and a column as wide as its widest
	 * node or stack. Inputs of inputs stack below their own consumer.
	 */
	bool bStackInputsFromConsumerTop{ false };
	/** When positive, each non-primary branch subtree gets its own slice at least this many cells below earlier siblings. */
	int32 BranchSliceGapCells{ 0 };
	/** Experiment: a branch slice clears only earlier slices it overlaps in X (within one cell), not the full width. */
	bool bBranchSlicesClearOverlapOnly{ false };
	/**
	 * Margin a comment box draws around its members. When positive, a branch slice also clears the
	 * boxes of comments it is not in, and keeps its own comment box off nodes outside that comment.
	 */
	double CommentPadding{ 0.0 };
	/**
	 * Experiment: a node that joins an arm from outside it, and the wires entering it from outside, are
	 * ordered on the spine side of the arms they pass, and wires into it are not kept straight.
	 */
	bool bJoinLanesTowardSpine{ false };
	/**
	 * A node whose exec input is not wired takes the column just before its earliest exec reader,
	 * not the first column. Entry nodes have no exec input and stay in the first column.
	 */
	bool bFloatingStartsBesideReader{ false };
	/**
	 * Experiment: the nodes of an execution cycle take columns in exec order from the cycle's entry,
	 * so only the edges that close the cycle point backward. Off: a cycle shares one column.
	 */
	bool bRankLoopBodies{ false };
	/**
	 * Experiment: a branch slice also moves back toward its spine until it is the slice gap clear of
	 * what it overlaps in X. Off: slices only move away from the spine.
	 */
	bool bBranchSlicesMoveTowardSpine{ false };
	/**
	 * Experiment: the inputs of a stacked input sit in a column to its left, top-aligned with it, and
	 * the gap before the reader's column widens to fit them, for readers whose input tree is at least
	 * this many levels deep (a reader's own inputs are level 1). A reader's own inputs still stack below
	 * it. 0: off, inputs of inputs stack below their own reader (I2).
	 */
	int32 DeepInputsGrowLeftMinDepth{ 0 };
	/**
	 * Experiment: a stacked input with at least this many stacked inputs of its own puts them in a column
	 * to its left, as DeepInputsGrowLeftMinDepth does, whatever the depth. 0: off.
	 */
	int32 WideInputsGrowLeftMinInputs{ 0 };
	/**
	 * Experiment: in a column of inputs to the left of their reader, each input moves down until its
	 * output pin is level with the pin it feeds, and inputs sit one microgrid apart instead of one per
	 * grid line, and the column keeps a cell clear of the reader when a wire from outside the column also
	 * feeds it. Off: the first input is top-aligned with the reader, the next ones one per grid line.
	 */
	bool bLeftInputsAlignToPins{ false };
	/** Experiment: extra grid cells before a column whose inputs grow left, for wires that pass it. */
	int32 LeftInputsExtraGapCells{ 0 };
	/**
	 * Experiment (Document): within a lifecycle band, a subsection whose exec nodes read a value from
	 * another subsection's exec node comes after it. 1: the provider moves up to just before its
	 * first reader. 2: also, each reader follows its provider right after it. 0: off.
	 */
	int32 ReadersFollowProviders{ 0 };
	/**
	 * Experiment: an input with no placed reader (a value nothing reads, or a pure-data cycle) is placed
	 * where its whole input stack is clear of other nodes, not only its own box. Off: only the input's
	 * own box is checked, so its stack may land on another stack.
	 */
	bool bStackFootprintAnchors{ false };
	/**
	 * Experiment (Document): an event whose delegate pin feeds a node in another subsection (a Bind
	 * node) is read right after that subsection. When nothing but other events it binds sits between
	 * them, the event moves right until it ends one cell left of that node, so the delegate wire is
	 * short and runs forward. Off: subsections keep band and name order.
	 */
	bool bBoundEventsFollowBinder{ false };
	/**
	 * Experiment (Document): an input whose execution readers, direct or through other inputs, sit in two
	 * or more slices of one branching node, and none in that node's own slice, stacks under that node
	 * instead of under its first reader, so its wires run forward into every slice. Off: R6 (earliest reader).
	 */
	bool bSharedInputsAtFork{ false };
	/**
	 * Experiment (Document): subsections that follow each other and hold only nodes with no wire share one
	 * row, left to right, instead of one slice each. Off: every subsection is its own slice.
	 */
	bool bUnwiredNodesShareRow{ false };
	/** Emit planned waypoints at the input and output edge of every column a long execution edge spans. */
	bool bColumnEdgeRouteWaypoints{ false };
	/**
	 * Move a subsection right until every data wire it receives from another subsection starts at
	 * least one cell before its consumer. Subsections that feed each other in a loop keep backward
	 * wires only on the loop-closing edges, the ones pointing up the page.
	 */
	bool bShiftSubsectionsForDataFlow{ false };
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
};

/** Intermediate bend locations corresponding to virtual nodes introduced for a long execution edge. */
struct FPlannedEdgeRoute
{
	FEdgeKey Edge;
	TArray<FVector2D> Waypoints;
};

/** Horizontal extent of one execution column, emitted when bColumnEdgeRouteWaypoints is set. */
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
};

struct FLayoutPlan
{
	TArray<FPlannedNodePosition> Nodes;
	TArray<FPlannedEdgeRoute> ExecutionRoutes;
	TArray<FPlannedColumn> Columns;
	TArray<FLayoutDiagnostic> Diagnostics;
	FLayoutStatistics Statistics;

	[[nodiscard]]
	bool HasErrors() const noexcept;
};

/** Maps an entry point to its lifecycle band: function entry, initialize, BeginPlay, Tick, other events, end. */
[[nodiscard]]
int32 ResolveEntryPointPriority(EEntryPointKind Kind, FStringView MemberName);

/** Rounds a requested coarse cell up to a whole visible major graph-grid square. */
[[nodiscard]]
double ResolveMajorGridAlignedCellSize(double RequestedCellSize, double FineGridSize, double MajorRulePeriod);

/**
 * Produces a deterministic plan without reading or mutating UObject/Slate state.
 * Invalid snapshot records are omitted and reported; valid disconnected records are still laid out.
 */
[[nodiscard]]
FLayoutPlan BuildLayout(const FGraphSnapshot& Snapshot, const FLayoutSettings& Settings = {});
} // namespace GraphFormatter::K2Layout
