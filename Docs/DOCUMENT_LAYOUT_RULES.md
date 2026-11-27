# Document layout rules (plan and status)

Owner request (2026-11-26): eight Blueprint layout rules that refine
[Canonical Reflow](CANONICAL_REFLOW.md). This file records the interpretation of
each rule, the `.graphformatter` rule that turns it on, and what the tests prove.

## Rules

| # | Rule | Interpretation | `.graphformatter` rule |
|---|---|---|---|
| R1 | Entry points run left to right; most common path straight | Primary spine = first linked execution output in pin order. "Most common" is not measurable statically. | existing |
| R2 | Order subsections Begin -> Tick -> Events -> End | Root priority from `EntryOrder` regex bands; ties keep authored order. | `SubsectionOrder = Lifecycle`, `EntryOrder` |
| R3 | Subsections own whole slices, >= 4 cells apart, top-left on the major grid | Complete bounds (providers included) snapped to the cell, shared left edge. Optional data-flow shift: a subsection that reads a value from another moves right until the reader starts a cell after the source; in a loop between subsections only wires pointing up the page may stay backward. | `AlignSubsectionBounds`, `SubsectionGapCells`, `SubsectionDataFlow = ShiftRight` (off in the project; see status) |
| R4 | First node top-left at origin | Whole-graph formats start at (0, 0); partial selections keep their authored anchor. | `DocumentOrigin = GraphOrigin` |
| R5 | At least one grid cell between nodes | Every node pair is one cell apart on some axis. | existing gaps |
| R6 | Inputs left-aligned, self on top, others below | One provider column; self/target first, then pin order, on whole-cell rows. For execution consumers the stack starts on the first whole cell below the lowest wired input pin, so no straight input wire passes through a provider. Nested providers stay level with their consumer. A shared input anchors to its leftmost consumer. | `InputLayout = StackFromConsumerTop` |
| R7 | Branches and sequences follow the subsection slice rules | Each non-primary branch subtree gets its own slice, four cells below earlier siblings. | `BranchSliceGapCells = 4` |
| R8 | Reroutes start at the next node's input, one at each spanned node's output | Routed wires get a knot at the input and output edge of every spanned column, on one lane; drops sit beside the pins. Backward wires visit the same edges right to left on a lane off the endpoints' rows, preferring the gutters beside their subsections. Spans come from both endpoint subsections. | `ColumnReroutes`, `MaxRerouteKnotsPerWire` |

## Style files

Lookup mirrors `.clang-format`: the nearest `.graphformatter` from the asset's folder
up to the project directory applies. `InheritParentConfig = true` applies a file on top
of the next one up; otherwise it replaces its parents. `DisableFormat = true` turns
formatting off for that folder and its subfolders (all graph types). `EntryOrder` lines
are case-insensitive regexes over `Kind:Name` (`Function`, `Event`, `CustomEvent`,
`Other`); `*` is the unmatched band; a file with its own lines replaces inherited ones.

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
