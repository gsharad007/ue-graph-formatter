# Canonical Reflow contract

> To be superseded by [FORMATTING_STYLES.md](FORMATTING_STYLES.md) (PROPOSED, 2026-11-28):
> one constraint ruleset with a Document and a Tidy style, no comparison gate or fallback.

This document is the source-of-truth behavioral contract for Blueprint/K2
formatting in Labrador. The checked-in [`Labrador/.graph-format`](../../../../.graph-format)
file selects the project policy in the same way that `.clang-format` selects a
source-formatting policy. Editor preferences remain useful for local experiments,
but the project style wins while **Use Project Formatting Style** is enabled.

## Decisions

1. **Format whenever the proposal is non-regressing.** The formatter computes the
   complete candidate before changing the graph. It applies that candidate, or an
   independently safe subset of its moves, only when the readability gate finds no
   new protected defect. A rejected candidate is a deliberate no-op with a
   diagnostic; it is not permission to apply a known-worse drawing.
2. **Keep semantics and presentation separate.** Formatting may move nodes
   and resize affected comments, but it does not add, remove, or reconnect semantic
   nodes. Routing (**+ Route Wires**, or `RouteWiresOnFormat = true`) may
   additionally add formatter-owned `UK2Node_Knot` presentation nodes and, with
   `ReplaceAuthoredReroutes = true`, replace author data reroute nets by direct
   links. Reroute chains collapse to their original logical edge for topology
   comparison.
3. **Treat execution islands as document subsections.** A subsection is an
   execution-only weakly connected component, normally rooted at an event,
   callback, function entry, or other node with execution output and no linked
   execution input inside the subsection. Data/delegate links between subsections
   are routing relationships and do not merge their layouts. Pure provider chains
   attach to the downstream subsection they feed; truly loose data-only islands
   are packed after execution subsections.
4. **Lay out subsections top-to-bottom and flow inside them left-to-right.** The
   first authored execution root is the anchor: its planned local `(0, 0)` is
   translated back to the root's nearest authored major-grid position. Later
   subsection roots share that X column and are placed below the complete bounds
   of the previous subsection. The default gutter is four major-grid cells and
   includes provider nodes.
5. **Solve execution-pin alignment before node-top Y snapping.** The primary
   execution spine uses the first linked execution output in semantic pin order.
   Preferred source and destination execution pins are kept horizontal whenever
   collision and branch constraints permit it. X columns remain on the major grid;
   a node top may leave the Y grid when exact execution-pin alignment requires it.
6. **Make columns visibly separate.** Each execution column begins after the
   widest node or input-provider compound in the previous column plus at least one
   complete major-grid cell. Nodes sharing a column use the same column X. A
   sub-cell horizontal gap is a protected regression.
7. **Group inputs as consumer-local provider shelves.** Pure inputs sit above or
   below their consumer, are ordered by the consumer's input-pin order, and use at
   least one major-grid cell horizontally and vertically. The widest provider in a
   consumer column defines the X clearance for that provider shelf. An impure
   upstream source is a forward-X floor, preventing a provider chain from folding
   behind its source.
8. **Use reroutes only when they make a safe route.** The first consumer-side
   terminal aligns to the destination input pin Y; the producer-side terminal
   aligns to the source output pin Y. Intermediate knots occupy deterministic
   clear channels. Backward wires use an explicit outside channel rather than
   disappearing behind nodes. If no route satisfies node, knot and topology
   gates, the original wire remains. A route may add a crossing only when the
   direct wire runs under a node ([soft crossings](READABILITY_SCORE.md)).
9. **Do not insert `Sequence` during formatting.** Adding a `Sequence` can change
   control-flow semantics and debugging order. It belongs in a separate,
   explicitly requested semantic-refactor command with its own proof and undo
   boundary. No style key can turn it on; the removed key
   `AllowSequenceInsertion = true` is rejected by the style loader.
10. **Require determinism and a constrained fixed point.** Canonical Reflow
    rebuilds its complete plan in memory until a second build returns the same
    positions. Preserve Human Layout rebuilds its preferred plan after each
    accepted conservative refinement. Every refinement is metric-gated, rolled
    back when unsafe or non-improving, and skipped while the remaining
    refinements continue. Mutation happens only after the selected mode reaches
    a deterministic fixed point.
11. **Allow horizontal spacing expansion without treating it as a redraw.**
    Preserve Human Layout may move more than its ordinary broad-movement fraction
    only through coherent in-memory refinements of at most one major-grid cell.
    Each accepted refinement must move its group rightward by one shared amount,
    keep Y unchanged, preserve authored left-to-right order within overlapping
    vertical rows, improve readability, and pass the existing absolute movement
    cap. Nodes in unrelated rows do not constrain each other's horizontal order.
    The refinement is classified before the ordinary movement-budget gate, and an
    accepted broad-spacing allowance remains active for later local cleanup in
    the same candidate. Vertical, backward, row-local order-changing, multi-cell,
    or non-improving broad moves remain rejected.

## Acceptance model

The safety gate is lexicographic for protected defects: a lower weighted total
cannot buy permission to introduce one. Crossings are the exception since
2026-11-27; they are a soft cost that other readability gains must pay for
([READABILITY_SCORE.md](READABILITY_SCORE.md)).

### Protected non-regression gates

- no new semantic-node overlap;
- no new horizontally adjacent node pair with less than one major-grid cell;
- no new backward execution edge or materially longer existing backward
  execution;
- no new bend or sub-cell gap on a preferred straight execution connection;
- no new wire travelling through a semantic node;
- no material backward-data regression;
- crossings (execution or data) added or swapped only when the weighted
  readability gain pays for them;
- no malformed links, topology changes, comment capture, fixed-obstacle
  collision, or incomplete geometry;
- one transaction, exact rollback on failure, and no dirty no-op.

The wire-under-node rule is checked by two independent measurements:

1. The adapter readability model measures every normalized logical edge using the
   same flattened Kismet spline geometry used by route planning. It also measures
   crossings, backward flow, preferred execution bends, and spacing.
2. A physical-graph safety oracle walks the actual `UEdGraphPin::LinkedTo`
   topology, follows formatter-owned reroute chains to their real endpoints,
   resolves the current pin anchors, renders each path with the Kismet spline
   approximation, and compares stable **wire + unrelated semantic node**
   identities. Planned reroute waypoints are substituted before any reroute node
   is materialized.

The second oracle exists deliberately rather than sharing the adapter's edge
normalization. A candidate is rejected if either measurement is incomplete,
exhausts its deterministic work budget, or introduces a new physical
wire-under-node identity. The primary layout, every accepted conservative
fallback, and the complete opt-in reroute plan all pass this check. If only the
reroute plan is unsafe, the accepted node layout is retained and the reroutes are
discarded.

When the complete canonical candidate fails one of these gates, the adapter tries
deterministic individual/group moves and keeps only moves that remain safe against
the whole graph. If none are safe, the correct result is unchanged graph state plus
an actionable diagnostic.

### Metric-gated iteration

The conservative fallback is a bounded in-memory iteration, not a sequence of live
graph edits:

1. Propose one coherent step, such as a node snap, an execution-suffix move, a
   provider-group move, a column-gap repair, or a reroute-chain alignment.
2. Measure the complete resulting graph against both the immediately accepted
   candidate and the authored baseline.
3. Check the independent physical wire/node oracle before accepting the step.
4. If a step regresses a protected metric, restore its in-memory positions, retry
   a smaller variant where one exists, and continue with later independent steps.
5. Recheck the converged candidate against the authored baseline, then apply it
   once in one Undo transaction. The live graph is never used as scratch state.

Diagnostics report how many in-memory step candidates were accepted or skipped.
Safety failures remain reviewable evidence; they do not stop later independent
improvements from being considered.

### Tie-break and calibration metrics

The following remain measured rather than hard global objectives: total rendered
wire length, drawing area, bend count after safety, semantic displacement, and
equal-count crossing-pair substitutions. They are useful for corpus regression and
the blinded bakeoff, but collapsing them into one score would encode subjective
trade-offs prematurely.

Two choices remain open for user/corpus calibration:

- how much compactness may be traded for fewer data-wire crossings once every
  protected gate is equal; and
- whether loop `Completed` outputs should override normal semantic pin order when
  selecting a subsection's primary execution spine.

Until corpus votes justify a different policy, compactness is only a tie-breaker
and the first linked execution output in semantic pin order is primary. These
defaults are deterministic and nonblocking; changing either is a formatting-style
decision, not a relaxation of a protected safety gate.

## Project style

Version 1 accepts these rules. Every formatting value comes from `.graph-format` files; there are
no per-user settings. `GraphFormatter.ShowSettings [/Game/Folder]` in the editor prints every key
with its value, source, default and help; `Labrador/.graph-format` lists all of them
([no per-user settings](FORMATTING_STYLES.md#no-per-user-settings-owner-2026-12-09)).

| Rule | Meaning |
|---|---|
| `LayoutMode` | `CanonicalReflow` or `PreserveHumanLayout`. |
| `PreserveLayoutMethod` | With `PreserveHumanLayout`: `RebuildEachGroup` (default) or `MinimalMoves`; was the console switch `GraphFormatter.Layout.PreserveLayoutUsesReflowRules`. |
| `ColumnGap` | Graph units between execution columns, at least one cell. Replaces `MinimumColumnGapCells` (only `1` still loads, with a note). Labrador: 160. |
| `DataNodeGapCells` (earlier `MinimumDataNodeGapCells`, `MinimumProviderGapCells`) | Whole major-grid cells around data nodes (nodes with no exec pins). |
| `CellSize`, `CommentPadding`, `ObstacleClearance`, `RouteSearchStep` | Graph units. Labrador: 128, 64, 48, 32. |
| `GridSnap`, `CrossingReductionSweeps`, `WorkBudgetPerPass`, `RouteDataWires`, `LongDataWireColumns` | Per-user editor settings until 2026-12-09. |
| `GenericAlgorithm`, `GenericLayerGap`, `GenericNodeGap`, `GenericCommentPadding`, `GenericCrossingReductionSweeps`, `GenericGroupBlueprintInputs`, `GenericInputGroupSpacingScale` | The generic layout (non-Blueprint graphs, and Blueprint selections the Blueprint layout cannot take); per-user editor settings until 2026-12-09. |
| `EventGroupGridCells` (earlier `SubsectionGapCells`) | Whole major-grid cells between complete event group bounds; with `EventGroupMinGapCells` above 0, the spacing of the lines a later group starts on. |
| `EventGroupMinGapCells` (earlier `SubsectionMinGapCells`) | 0: a fixed `EventGroupGridCells` gap. N: a later group starts on the next `EventGroupGridCells` line at least N cells below the previous one. Labrador: 2. |
| `BoundEventColumn` | `Origin` (default): delegate wires move no subsection. `BeforeBinder`: a bound event read after its binder ends one cell left of the Bind node. |
| `BoundEventOrder` | `AfterBinder` (default since 2026-12-11; replaces the `BoundEventAfterBindNode` experiment): an event bound by a Bind node in another event group comes right after that group. `EntryOrder`: the event keeps its `EntryOrder` place. |
| `RouteWiresOnFormat` | Whether ordinary formatting may invoke topology-changing rerouting. Labrador sets this `true` (owner decision 2026-11-27). |
| `ReplaceAuthoredReroutes` (earlier `CleanUpReroutes`) | A routed Canonical Reflow format first replaces author data reroute nets by direct links, in the same Undo step; the router then adds reroutes for the new layout. Commented, snapped and exec reroutes stay. Labrador sets this `true` (owner, 2026-12-07); a folder file can set it `false`. |
| `RequireStableResult` (earlier `RequireFixedPoint`) | Require the selected layout mode to give the same layout when formatted again in memory, before the graph changes. |
| `AllowSequenceInsertion` | Removed 2026-12-09. `false` loads with a note to delete the line; `true` is rejected. |
| `InheritParentConfig`, `DisableFormat` | Per-folder lookup and opt-out; see [document rules](DOCUMENT_LAYOUT_RULES.md#style-files). |
| `EventGroupOrder`, `EntryOrder`, `AlignEventGroupBounds`, `EventGroupDataFlow`, `DocumentOrigin`, `InputLayout`, `BranchPathGapCells`, `ColumnReroutes`, `MaxReroutesPerWire`, `LaneBranchReroute`, `LaneReroutes`, `WireModel`, `LaneRowSpacing` | Document rules R2-R8; see [document rules](DOCUMENT_LAYOUT_RULES.md) and [names](FORMATTING_STYLES.md#names-owner-request-2026-12-09) for the keys renamed on 2026-12-09. |
| `BranchPathClearsOverlapsOnly`, `BranchPathPacking`, `JoinedNodesOnMainLineSide`, `UnwiredExecInputBesideReader`, `EndNodesOnPinRows`, `NestedCommentsGrowParents`, `CommentSplitSkipsRerouteOnlyParts`, `AuthoredRerouteStaysInComment`, `LaneMaxDistanceCells`, `LaneEndsAtPreviousColumn`, `WiresFromOnePinShareLane`, `SharedLaneSingleSide`, `LaneClearsOnlyNearReroutes`, `LaneClimbsToUpperReaders`, `LaneBundlesFromOneNode`, `ReserveRowsForDataWires`, `NearMissWireTakesLane`, `LaneEndsWithCornerReroute`, `CornerClimbInColumnGap` | Console switches until 2026-12-09, now file keys with the same defaults; `LaneRulePreset` (old) sets the four lane keys. See ShowSettings for one-line help. |

Unknown rules, unsupported versions, invalid values, and semantic Sequence
insertion fail closed before graph mutation. Safety invariants are not
configurable.

## Evidence required for release

The implementation is not considered validated by compilation alone. Release
evidence must include:

1. engine-independent layout/style/router automation tests;
2. the current real-Blueprint corpus using fresh `.T3D` twins;
3. first-pass topology and source-immutability checks;
4. second-pass zero-change checks with stable geometry;
5. visual inspection or blinded votes for representative dense graphs.

Each result must state what it proves. In particular, a passing headless geometry
test does not prove that every Slate-rendered graph looks human-authored.
