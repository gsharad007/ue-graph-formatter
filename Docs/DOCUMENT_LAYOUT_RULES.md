# Document layout rules (plan and status)

Owner request (2026-11-26): eight Blueprint layout rules that refine
[Canonical Reflow](CANONICAL_REFLOW.md). Restated as constraints, with the Document and Tidy
styles, in [FORMATTING_STYLES.md](FORMATTING_STYLES.md) (PROPOSED, 2026-11-28). This file records the interpretation of
each rule, the `.graph-format` rule that turns it on, and what the tests prove.

## Rules

| # | Rule | Interpretation | `.graph-format` rule |
|---|---|---|---|
| R1 | Entry points run left to right; most common path straight | Primary spine = the arm that reaches the most nodes (owner, corrected 2026-11-29; `K2/K2ExecutionSpine.h`), so an arm with extra steps before a merge stays straight. Other arms sit above the line when their exec pin is above the spine pin, below when it is below. Ties, single outputs and Sequence nodes: first linked output in pin order. Was: always pin order; briefly (run29) the arm with the fewest nodes before a merge. | existing |
| R2 | Order subsections Begin -> Tick -> Events -> End | Root priority from `EntryOrder` regex bands; ties keep authored order. | `EventGroupOrder = Lifecycle`, `EntryOrder` |
| R3 | Subsections own whole slices, >= 4 cells apart, top-left on the major grid | Complete bounds (providers included) snapped to the cell, shared left edge. Optional data-flow shift: a subsection that reads a value from another moves right until the reader starts a cell after the source; in a loop between subsections only wires pointing up the page may stay backward. | `AlignEventGroupBounds`, `EventGroupGridCells`, `EventGroupMinGapCells` (2: start on the next 4-cell line at least 2 cells below, 2026-12-04), `EventGroupDataFlow = ShiftRight` (on in the project; see status), `BoundEventColumn` (Origin: delegate wires move nothing), `BoundEventOrder` (AfterBinder: a bound event follows its binder's group, 2026-12-11). Names before 2026-12-09: `Subsection*`. |
| R4 | First node top-left at origin | Whole-graph formats start at (0, 0); partial selections keep their authored anchor. | `DocumentOrigin = GraphOrigin` |
| R5 | At least one grid cell between nodes | Every node pair is one cell apart on some axis, except inside one R6 input stack, where one microgrid (16) is the minimum. | existing gaps |
| R6 | Inputs below their node, left-aligned with it | Inputs go below the node that reads them, at its left edge, in pin order (self/target first). The first starts on the first grid line at least one microgrid below the node; rows are measured from the node's top. Small inputs share a row one microgrid apart; one that does not fit the rest of the row starts the next grid line. Inputs of inputs stack below their own reader. A column is as wide as its widest node or input stack, and the next node in the column clears the whole stack. A shared input stacks with its earliest execution reader, direct or through other inputs, under the reader one hop closer to it (2026-11-30; before, an input read only by inputs took the one with the smallest key). Input wires (pure, exec-free source) are never counted as backward or wire-under-node and get no new reroutes. | `InputLayout = StackBelowConsumer` (old name `StackFromConsumerTop` still accepted) |
| R7 | Branches and sequences follow the subsection slice rules | Each non-primary branch subtree gets its own slice, one cell below earlier siblings (four until 2026-12-01). | `BranchPathGapCells = 1` (earlier `BranchSliceGapCells`) |
| R8 | Reroutes start at the next node's input, one at each spanned node's output | Routed wires get a knot at the input and output edge of every spanned column, on one lane; drops sit beside the pins. Backward wires visit the same edges right to left on a lane off the endpoints' rows, preferring the gutters beside their subsections. Spans come from both endpoint subsections. A generated lane's columns are the nodes between its row and the wire's ends (2026-12-07). Over the knot cap: the first input edge, then output edges only, spread to fit. Wires from one pin share a lane, trunk to the farthest reader in the source's event group; each reader branches from a lane reroute, never a new one, and its branch enters no other event group. With `LaneReroutes = Branches` (project, 2026-12-08) a generated lane keeps only its first reroute, its last, and the ones readers branch from. | `ColumnReroutes`, `MaxRerouteKnotsPerWire`, `LaneBranchKnot = PreviousExit \| NextEntry`, `LaneReroutes = Branches \| ColumnEdges` |

## Style files

Lookup mirrors `.clang-format`: the nearest `.graph-format` from the asset's folder
up to the project directory applies; nothing above the project directory is read, and
there are no per-user settings (2026-12-09). `InheritParentConfig = true` applies a file on top
of the next one up; without it (or with `false`) the file replaces every file above it.
`DisableFormat = true` turns formatting off for that folder and its subfolders (all graph
types) until a nearer file sets it `false` or replaces the chain. `EntryOrder` lines
are case-insensitive regexes over `Kind:Name` (`Function`, `Event`, `CustomEvent`,
`Other`); `*` is the unmatched band; a file with its own lines replaces inherited ones.

## Status (2026-11-27, seventh pass)

- Corpus and scorecard measure true 1:1 sizes. Whole project: 2,434 of 2,802 graphs better,
  0 worse, penalty -49%, sub-cell gaps -79%, long wires x5 ([READABILITY_SCORE.md](READABILITY_SCORE.md)).
- Fixed: reroute pin anchors (half-knot offset) and crossings paid for by invisible knot grazes.
- Suite 171/175; the four failures and why are listed in READABILITY_SCORE.md.

## Status (2026-11-27, sixth pass)

- Crossings are a soft, weighted cost, not a rejection ([READABILITY_SCORE.md](READABILITY_SCORE.md)).
  On the 56 shifted assets: 297 of 324 graphs better than their original, 0 worse; 66 graphs
  trade crossings for larger gains. `WidgetHandling` now takes the shifted layout.
- Node sizes are measured from detached 1:1 widgets. The old capture was wrong for 80 of 97
  nodes on zoomed-out graphs, which left sub-cell gaps (rule 5) the formatter could not see.
- Fixed: preserved reroute knots no longer push their component down, which made a second format
  move it back up (LoomLift corpus, LiveSlate fixed point).
- Full suite: 172/175 pass. The remaining failures predate this work: ResourceCarrier
  Canonical and Preserve grid-X, and PlannedPinReconstruction. Preserve
  `AttachHeldItemToSocket` now converges in two presses instead of stopping early (new
  sub-assertion inside an already-failing test).

## Status (2026-11-27, fifth pass)

- `SubsectionDataFlow = ShiftRight` is on in the project style (owner decision, against the
  fourth-pass evidence below). Full suite: 155/161 pass, same 4 pre-existing failures.
- Whole-project [scorecard](SCORECARD.md) (1,027 assets, 2,813 graphs): the shift moved a
  subsection in 66 graphs / 56 assets. Same-build A/B on those assets: the final layout differs
  in 23 graphs; backward data wires improve in 22, drawing area grows in 14. Of the 66, the
  gate accepts the shifted full layout in 22 and rejects or trims it in 44, as in WidgetHandling
  (images in `scorecard/`).
- R4 conflict observed on real graphs: the first subsection moves right in
  `BP_LookAtPlayer.CheckOcclusion` (1536) and `ABP_LogbookArmature.AnimGraph` (384).
- The core now reports every shift (`SubsectionShiftedForDataFlow` diagnostic).

## Status (2026-11-28, fifth pass)

- R6 replaced: inputs stack below their node (rule above). Specs: 10 R6 cases, R5 narrowed.
  TESTED-PASS (66/66 `K2Layout`). Written before the code but not run red in between.
- Input wires exempt from backward and wire-under-node in the gate, the corpus oracle, the
  benchmark metrics and the scorecard (`input` wire flag, `stacked_input` node flag).
  Stacked-input pairs are exempt from the sub-cell horizontal gap rule and the corpus
  major-grid X check (they must sit on the microgrid instead).
- Full suite 158/161. Canonical corpus all pass; WidgetHandling takes the full layout,
  wire-under-node 1->0, backward data 1->0, second pass unchanged
  (`Docs/images/r6_widget_handling.png`).
- Still failing: PlannedPinReconstruction (pre-existing); Preserve DrinkMe
  BindBrewButtonEvent (second pass moves 5) and Preserve ResourceCarrier
  UpdateItemPlacement (second pass moves 52). R6 is a document rule and does not apply in
  Preserve; UpdateItemPlacement's non-convergence appeared once input wires stopped
  blocking the second pass (INFERRED). Cause of both: UNKNOWN.
- Not tested: live editor formatting, Slate sizes against the stacked rows, the
  whole-project scorecard.

## Status (2026-11-27, fourth pass)

- Full `GraphFormatter.*` suite: 151/157 pass; the same 4 pre-existing failures (below).
  New specs: R3 data flow (8 cases), backward R8 reroutes (4), style parsing (3 changed).
  Red before the code, green after: 4 shift cases, 2 backward-reroute cases, the parse
  cases. The rest guard behaviour that must not change (grid, origin, fixed point, rule off).
- `RouteWiresOnFormat = true`: Format Graph now adds reroutes (owner decision).
- Data-flow shift, real Blueprints (same binary, rule toggled): it fixes the WidgetHandling
  backward wire only by getting its full layout rejected. The forward wire into the lower
  slice must cross its reader's incoming execution wire, which the crossing gate forbids, so
  the graph falls back (overlaps 2->2, wire-under-node 4->3) instead of the full layout
  (2->0, 4->0, backward data +1744). TESTED-FAIL as a project default; kept off.
- Experiment, judging a rejected full layout together with its planned reroutes: accepted
  0 of 35 attempts (13 wire under node, 9 data and 6 execution crossings, 4 bent execution
  wires, 3 overlaps); a 10x routing budget changed nothing. TESTED-FAIL; code removed.
- Not measured: how often real backward wires now get right-to-left column reroutes.

## Status (2026-11-26, third pass)

- Full `GraphFormatter.*` suite: 141/145 pass. The 4 failures (LiveSlate LoomLiftCatWalk,
  Canonical and Preserve ResourceCarrier repro, PlannedPinReconstruction) also fail on the
  original code; their cause is UNKNOWN.
- R6 change (stack below the wired-pin band, shared input at the leftmost consumer):
  both proven red->green by reverting each fix. Real-Blueprint corpus A/B: new
  wire-under-node pairs 325 -> 55; exec-adjacent-under-provider 180 -> 9; primary layout
  fully accepted on 4 of 12 graphs (was 3), 74 of 142 individual formats.
- Remaining wire-under-node categories: 19 data from a provider under a lower provider,
  9 exec adjacent, 8 data adjacent, 4 data backward next to knots, small others.
- New failing assertion inside the already-failing Canonical ResourceCarrier test:
  WidgetHandling backward data distance increases. Cause: cross-subsection wire
  `AddHUDWidget.ReturnValue` (TryCreateWidget) -> `CloseWidget.Handle` (TryRemoveWidget);
  R3's shared left edge makes it backward. The formatter's gate accepts it (spacing and
  wire-under-node improve). Policy decision pending.
- Diagnostics: when the full layout is evaluated the report adds "Wire-under-node
  analysis" (categories and samples) and "Backward data analysis".
- `RouteWiresOnFormat` stays `false`, so R8 knots appear only with **Format + Route Wires**.
- Not tested: Slate rendering, the editor `DisableFormat` notification, visual review.

## Known limits

- Slices are rigid Y shifts; an edge from a lower slice into a merge bends upward.
- Pure nodes with no resolvable consumer do not move with any slice.
- Column knots sit on the column edges; a provider stack in the corridor can block a lane,
  in which case the router tries other lanes or leaves the wire direct.
- With the data-flow shift, a first subsection that reads from a later one moves right, so
  R4's first-root-at-origin gives way; the document's top-left still starts at (0, 0).
- The remaining direct-wire rejections are mostly long wires from shared inputs and wires
  under adjacent input stacks; reroutes on their own did not make those layouts acceptable.
