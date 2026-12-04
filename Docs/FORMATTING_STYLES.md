# Formatting styles: one ruleset, two aims

Status 2026-11-28, third revision: **PROPOSED spec, partly implemented** (H3, Document
independence of authored positions, input ownership; see Results). "Owner" marks decisions of
2026-11-28; "review" marks decisions adopted from the review of the first revision; "review 2"
from the design review of the second.
Supersedes [CANONICAL_REFLOW.md](CANONICAL_REFLOW.md) and Preserve Human Layout once implemented;
[DOCUMENT_LAYOUT_RULES.md](DOCUMENT_LAYOUT_RULES.md) R1–R8 are restated here as constraints.

## Why

Today the formatter builds a layout, compares it with the authored graph ("no new defect"),
and when that comparison fails (729 of 2,471 graphs in `touched_3mo/run`) takes it in small safe
steps. The rules are never stated as conditions the output must meet, so the result depends on
the authored layout and Preserve cannot reach a fixed point. This spec states the rules once, as
constraints on the output, and defines two styles that differ only in their objective.

**Two outcomes, never confused.** Changing what a Blueprint does (H1–H3) is a *failed* format:
the graph is restored before the command returns. A drawing that still breaks a layout
constraint is a *completed* format with a diagnostic.

**The authored-graph veto goes; the checks stay.** Constraints are evaluated on the applied
output, not on a planned candidate. The conservative fallback is **kept as the comparison
baseline** (`touched_3mo/run3`) until the replacement is measured against it on the same assets.

## Units and geometry

- `cell` = resolved major grid (128 in the project); `micro` = editor snap grid (16).
- Node sizes are the node widgets at 1:1 (detached capture or live panel).
- **Semantic nodes** are every node except comments and reroutes. G1, G2 and the document origin
  use semantic-node rectangles only; comment rectangles and routing lanes may extend outside.
- "On the grid" for columns means **column X** (node left edge). A node top may leave the Y grid
  when exact exec-pin alignment (F1) requires it: connected exec **pins** align, not node tops.
  Only subsection bounds (S2) snap their top-left to the major grid.
- Pin positions must be measured. A rule that depends on an estimated pin offset (no measured
  pin) is **NotEvaluated**, not Met (review 2).

## Hard invariants (failure, never configurable)

- H1 Topology is unchanged after collapsing formatter-owned reroutes only: every logical edge
  keeps its exact endpoint pins.
- H2 No semantic node is inserted, removed or reconnected (no Sequence insertion).
- H3 Atomic apply: on any failure the pre-format graph (positions, links, comments, knots, dirty
  flag) is restored **before the command returns**, without relying on the user's Undo. A
  completed format is exactly one Undo entry. A no-op creates no Undo entry and leaves the dirty
  flag as it was. *Implemented 2026-11-28:* on a fatal reroute failure `FormatInternal` ends its
  own transaction and applies it in reverse with `Undo(false)`, leaving no Undo or Redo entry.
  Inside a caller's transaction a rollback would also revert the caller's edits, so a format
  **with routing** is refused before any edit (review 2). Node-only formats cannot fail fatally
  and still run nested. No in-repo caller formats inside its own transaction today.

## Layout constraints (met, or reported)

| # | Constraint | Config |
|---|---|---|
| S1 | A subsection is an exec-connected island with its roots. An input belongs to the subsection of its **earliest reader, direct or through other inputs** (review 2), in the subsection order decided from exec islands **before** inputs are assigned, so ownership cannot change the order that decided it. Never by authored position. Within the owning subsection it stacks under its reader with the lowest pin order, then stable key. Data-only islands follow all subsections. | |
| S2 | Subsections stack top to bottom, each a whole slice (inputs included), top-left on the major grid, `SubsectionGapCells` apart, with a shared left edge **before S3 shifts**. | `SubsectionGapCells` (4) |
| S3 | A subsection that reads a value from another moves right of it; in a loop between subsections only wires pointing up the page stay backward. | `SubsectionDataFlow` |
| F1 | Exec flows left to right in columns; the primary spine (first linked exec output in pin order) has exec pins aligned horizontally. | |
| F2 | Each non-primary branch or sequence output gets its own slice, `BranchSliceGapCells` below earlier siblings. | `BranchSliceGapCells` (1 in `Labrador/.graphformatter`) |
| F3 | A column starts `MinimumColumnGapCells` after the widest node or input stack before it. | `MinimumColumnGapCells` (1) |
| I1 | Inputs stack below their reader, left-aligned, in pin order; first row on the first grid line at least one `micro` below the reader's top-measured height; small inputs share a row one `micro` apart; an input that does not fit the rest of the row starts the next grid line. | `InputLayout` |
| I2 | Inputs of inputs stack below their own reader. | |
| G1 | No two semantic nodes overlap. A reroute centre is not inside a semantic node. | |
| G2 | Any two semantic nodes are one `cell` apart on some axis, except inside one input stack (`micro`). | |
| W1 | No non-input wire, **as drawn**, passes under a semantic node. With routing off that is the direct wire; with routing on, the routed wire. The diagnostic says which. | `RouteWiresOnFormat` |
| W2 | Routed wires: a reroute at the input and output edge of each spanned column, one lane; backward wires right to left beside their subsections; at most `MaxRerouteKnotsPerWire`. | `ColumnReroutes`, `MaxRerouteKnotsPerWire` |
| W3 | Exec wires point backward only inside a loop. | |
| C1 | A comment wraps exactly its members plus `K2CommentPadding`: it contains no non-member and does not partly overlap another comment. | |

Input wires (pure, exec-free source to its reader) are exempt from W1 and W3 by design. There is
no width or length limit (owner).

### Status of each constraint

Each format reports every constraint as **Met**, **Violated** (with the nodes or wires involved),
**NotApplicable** (rule switched off, or nothing to check), or **NotEvaluated** (for example a
work budget ran out). A stable imperfect result reports the same Violated set on the next press
and makes no edit.

### Precedence when constraints conflict (PROPOSED order)

Higher wins; the lower one is reported as Violated.

1. H1–H3.
2. Scope: unselected nodes and unselected comment rectangles stay fixed.
3. G1 no overlap.
4. F1 straight spine and column grid; F3 and G2 gaps.
5. S2, S3, F2 subsection order and slices; I1, I2 input stacks.
6. C1 comment membership.
7. W1 no wire under a node, then W3.
8. Crossings (fewer is better), then W2, then compactness.

Ties are broken by entry name (subsection roots only), then stable key (node object name, then
GUID), then pin order. Never by authored position in Document.

## Owner convention: the straight line follows the continuing flow (2026-11-29)

- Owner (corrected 2026-11-29): keep the flow going straight. The arm that reaches the most nodes
  is the line, so an arm with extra steps before a merge stays straight and the shorter arm
  detours. A detour sits above the line when its exec pin is above the spine pin, below when it is
  below. Arms that never merge, or only share a Return: the same rule. Ties and Sequence: pin
  order. Reference drawing: authored `BPC_ResourceCarrier.CanSocketHeldItemInTarget`.
- *Implemented (TESTED-PASS, `StyleContract.OwnerConventions.SpineFollowsContinuation`, 6 cases:
  `EarlyExitAbove`, `EarlyExitBelow`, `SharedExit`, `ExtraStepsOnTrue`, `ExtraStepsOnFalse`,
  `EqualArms`):* one function, `K2/K2ExecutionSpine.h`, picks the spine output for the layout, the
  scorecard and the corpus tests. The layout core gives the spine child slot 0 and places the
  other arms above or below it by pin order (`BuildSliceKeys`, `SeparateBranchSlices`).
- Root cause of the six one-cell dips at Target readers in `CanSocketHeldItemInTarget` (run26):
  INFERRED, the old pin-order spine split the straight line into alignment blocks; after this
  change the dips are gone (`StyleContract.OwnerConventions.TargetInputAboveReader` now also checks
  that the wires into and out of the reader are straight).
- `run29` used the first, superseded wording (fewest nodes before a merge). Its numbers do not
  describe the current rule; see run30 and run31 below.
- `run29` (OBSERVED, 2,471 graphs; the bent count uses the new spine, so authored counts moved
  too): `CanSocketHeldItemInTarget` bent main wires 11 → 0, wires under nodes 0. Press two moves
  nothing. Against run26: wires under nodes 920 → 895, crossings 19,002 → 19,730, long wires
  1,735 → 1,933. Corpus F1: 52 bent wires in 12 assertions → 8 in 8. Suite 209 pass, the same 10
  fail.
- `run30` (OBSERVED, corrected rule, 2,471 graphs, against run29): bent main wires 517 → 491,
  crossings 19,984 → 19,448, long wires 1,964 → 1,691, wires under nodes 896 → 992. Press two moves
  nothing. The increase is mostly non-spine exec wires (137 → 185, `tmp_renders/through_diff.py`):
  the shorter arm's wire to the merge now passes the straight arm's nodes, and the router leaves
  it direct. `CanSocketHeldItemInTarget`: 0 bent, 0 under nodes.
- Router findings (OBSERVED, `tmp_renders/through_reasons.py`, 564 wires under nodes in run31):
  240 sit at an authored multi-link reroute the router will not touch; 244 ran out of the per-wire
  work budget (1,000,000 split over every wire in the graph). A broad-phase box test (2026-11-30,
  `K2RerouteRouter.cpp`, same results within budget) cut exhausted wires 1,555 → 1,444 and changed
  one graph. A 10x budget on the 30 worst assets: exhausted 659 → 268, wires under nodes 370 → 369,
  +0.8 s over 346 graphs; the freed wires mostly end as "No deterministic routing channel". The
  limit is the candidate shapes (one lane above or below everything in the wire's X range), not
  the budget. Default budget unchanged.
- Input ownership fix (2026-11-30, `K2LayoutCore.cpp` `BuildInputStacks`). Defect: an input read
  only by other inputs stacked under the one with the smallest key, and an input with a direct
  late reader ignored an earlier indirect one (`BPC_SoftRevealSource`: `GetComponentByClass` under
  the 11th column, wires back to the 2nd). Now each input takes its earliest reachable execution
  reader and stacks under the reader one hop closer. TESTED-PASS: `K2Layout.DocumentRules` two new
  cases (input read only by inputs; late direct vs early indirect reader), press two stable. Suite
  213 pass, the same 10 fail. `run32` against run31 (OBSERVED): backward input wires 9,780 → 9,619,
  their length 15,872 → 14,828 cells, crossings 19,448 → 19,210, long wires 1,691 → 1,663, wires
  under nodes 992 → 985; press two moves nothing. Worse: `BP_GYM_AnalogicInteraction_Lever_3` (an
  event pin read 15,000 units up in another subsection now runs down the left column) and
  `BPC_SoftRevealSource` crossings +61 (the shared input's forward wires to far readers).
- Bent else-if chains (2026-11-30, regression since run30). With every `then` arm above the spine,
  `OrderAlignmentBlocks` re-sorted layers by each block's mean position, added crossings, and
  `PlaceExecutionLayers` dropped every alignment block (`AlignmentRejectedCrossings`), so each node
  was placed alone (`BP_GYM_AnalogicInteraction_Lever_3.OnStopInteraction`: four bent Branch links).
  Fix: outside Preserve, blocks also keep the crossing-optimized order of every layer; if that
  is cyclic, the old ordering is used. TESTED-PASS: `K2Corpus.ElseIfChain.Lever3StaysStraight`
  (fails with the fix off: the same four links). Layout-core fixtures of the same shape stay
  straight with and without the fix, so they do not reproduce it. Suite 217 pass, the same 10
  fail. `run33` against run32 (OBSERVED): bent main wires 490 → 395, graphs with relaxed blocks
  12 → 5, crossings 19,210 → 19,186, wires under nodes 985 → 988; press two moves nothing.
- Branch-slice experiments (2026-11-30, all default OFF, PROPOSED). `A′`
  = `GraphFormatter.Experiment.BranchSlicesClearOverlapOnly` (slices move apart only where they
  overlap; a join is a node entered from outside the arm and its ancestors). `B` =
  `--rule BranchSliceGapCells=1`. `step 1` = `GraphFormatter.Experiment.JoinLanesTowardSpine`
  (lane order constraints put a join's lane on the spine side). `Lever_3.OnStopInteraction`
  height 4,390 → 1,958 with all three, the four `Set Speed` tops on one row (OBSERVED); step 1
  alone makes it taller (5,030). Corpus (OBSERVED, 2,471 graphs):

  | Run | Config | Under nodes | Bent main | Crossings | Long wires | Press two changes |
  |---|---|---:|---:|---:|---:|---|
  | run33 | default | 988 | 395 | 19,186 | 1,662 | 0 |
  | run34 | A′ + B | 1,089 | 393 | 18,998 | 1,203 | 2 graphs |
  | run35 | B | 1,055 | 399 | 18,980 | 1,317 | 2 graphs |
  | run36 | step 1 + A′ + B | 1,082 | 389 | 18,978 | 1,197 | 2 graphs |
  | run37 | run36 + press-two fix | 1,082 | 389 | 18,978 | 1,197 | 0 |

  Overlaps 6, backward exec 76, fallbacks 0 in all five. C1 graphs 20 in run34–37 (open).
- Press-two fix (2026-11-30). Defect: the Document lane pass skips wires that already carry
  generated reroutes but did not register their lanes, so on press two the remaining wires saw
  free rows that press one had filled, chose other lanes, and the router added reroutes
  (`BPC_Interactable_Push` +4, `BPC_Interactable_HoldableItemOrPush` +6; no node moved). Fix
  (`K2GraphFormatter.cpp`, before the lane loop): every existing generated route whose reroutes
  share one row registers that row and span, the same span rule as `PlanRerouteLane`. run37
  against run36 (OBSERVED): press two changes 0 graphs, every other total identical. Suite 217
  pass, the same 10 fail (switches off). No dedicated test yet.
- Comment boxes overlapping (2026-11-30). With slices on (run37) 13 new graphs had two comment
  boxes partly overlapping (no split; renders `tmp_renders/c1_*_case.png`). Causes: a reroute
  placed after the layout stretched its comment box into the next one (7); node groups closer
  than two comment margins, 2 x `K2CommentPadding` (3); a slice moved under another comment's
  box beside its nodes (4). Fixes: (1) `SeparateBranchSlices` measures a placed node by the box
  of every comment the slice is not in, and adds the slice's own margin when the node is outside
  the slice's comment (`FLayoutSettings::CommentPadding`). (2) After reroutes are placed, when one
  horizontal line separates two overlapping comments' members, everything from the lower box's
  top down moves down whole cells until the boxes are apart (whole-graph Document formats only).
  OBSERVED: run39 (slices on) C1 graphs 20 → 4; run40 (default) 7 → 3; press two changes 0 in
  both; other totals within 0.5%. New in run39: `BP_LightSatDamageFusebox`.
- Correction (2026-12-01): the `Fusebox` boxes were stretched by user reroutes, not router ones.
  Fix 2 compared member boxes 3 units apart; the applied boxes are snapped outward to the grid and
  overlapped by 16. Fix 2 now compares snapped boxes and counts touching as overlap (as C1 does);
  the decision is `FindCommentFrameShift` in `K2/K2CommentFrames.cpp`. OBSERVED: run41 (slices on)
  C1 graphs 4 → 3, run42 (default) 3; press two changes 0; all other totals equal to run39/run40.
  The 3 left predate this work (in run33); `BPC_ActorHover` is two comments side by side on one
  spine (left/right overlap), which neither fix handles. Router reroutes are not comment members
  when boxes are sized (INFERRED from `ComputeCommentBounds` running before routing; not tested).
  TESTED-PASS: `K2.CommentFrames` (8 cases) and `K2Layout.DocumentRules` "C1 branch slices keep
  comment boxes apart" (3 cases; each checks the defect with the comment margin 0). Suite 228
  pass, the same 10 fail.
- Defaults (2026-12-01, owner request): `BranchSliceGapCells` 4 → 1 (`.graphformatter`), and
  both slice switches default to 1 (`0` turns each off). run43 (defaults) equals run41 on every
  total; against run42 (old defaults): crossings 19,159 → 18,967, long wires 1,672 → 1,206, C1
  graphs 3 → 3, press two changes 0 (OBSERVED).
- Side-by-side comment boxes (2026-12-01). When no horizontal line separates two overlapping
  comments, the box that starts further right moves right whole cells, with every node right of
  its left edge in the rows of the two comments' layout components; members of the left comment
  stay (`FindCommentFrameSideShift`). Skipped when a moved node would land on a node that stays,
  a third comment would have members on both sides of the cut, or a new overlap would appear.
  Both shifts now check the boxes the comment split will draw: `SplitCommentSlices` is the one
  split rule, used by the shift check and by the split itself; generated reroutes are not
  members. Without this the check saw unsplit boxes and moved 28 graphs by up to 6,144 units
  (run44, discarded). run45 against run43 (OBSERVED): C1 graphs 3 → 0, press two changes 0,
  4 graphs moved: `BPC_ActorHover`, `TEST_LabActorReferences` (2 pairs), `VM_Ship_Data__VisitFeature`
  (+1 wire under a node, +1 long wire), and `BPC_DomeExperienceCamera` (a 128-unit gap the old
  check opened is gone; no boxes meet). Renders `tmp_renders/side_*.png`. TESTED-PASS:
  `K2.CommentFrames` 15 cases. Suite 235 pass, the same 10 fail.
- Exec reroutes and loose start nodes (Document, 2026-12-01, owner: "first empty cell after the
  exec node"). (1) A user reroute on an exec wire takes no column: the core sees one wire from the
  source to the reader; the reroutes are placed on the reader's pin row afterwards. (2) A wire
  point that leaves its branch arm moves with the arm but does not size it. (3) Side shift: when
  the wide rows are refused, the rows of the two boxes alone are tried. (4) A node whose exec
  input is not wired takes the column before its earliest exec reader, not the first column
  (`GraphFormatter.Experiment.FloatingStartsBesideReader`, default 1). Entry nodes have no exec
  input and stay. Without (4), `BPA_ResourceNodeHarvester.PassiveCapture` was 3,200 wider: the
  loose node sat under the entry and its comment covered the top row. run48 against run45
  (OBSERVED, 2,471 graphs): width 3,974,538 → 3,920,153; wires under nodes 1,075 → 1,033; bent
  main wires 388 → 359; long wires 1,207 → 1,154; crossings 18,967 → 19,083 (+86 in
  `WBP_CC_ShipInfo__CF_PilotingSkillDescriptor`, +37 in `BP_TheLight__EventGraph`); backward exec
  76 → 77 (`Lever_4`); C1 0; press two 0. TESTED-PASS: `ExecRerouteTakesNoColumn`, DocumentRules
  "unwired exec input". Suite 239 pass, 9 fail (the known list less `WorldItem`).
- Merging exec reroutes (2026-12-01). In run48, wires merging into one reroute caused +89 of
  the +116 crossings (51 graphs): the reroute sat on its reader's row, about 170 units right of
  the source and up to 2,000 below, and the steep curves into it wrapped around each other.
  (5) When every wire into a reroute comes from one node, the reroute sits two grid steps right
  of that node, on the reader's row clamped to the source pin rows, and the knot passes leave it
  there. Skipped when it would land on a node. Wires from different nodes keep (1): the merge
  spot dragged the other wire under a node (`BPC_LightSatCommands`, fi2). run50 against run45
  (OBSERVED): crossings 18,967 → 18,969 (`WBP_CC_ShipInfo` 62 → 30); bent main wires 388 → 365
  (`WBP_CC_ShipInfo` +5: the reroute→Return wires now drop); other totals as run48. Renders
  `tmp_renders/fanin_ship_final.png`. TESTED-PASS: `MergeExecRerouteBesideSource` (fails with
  (5) off). Suite 240 pass, the same 9 fail.
- Terminal staircase (Document, 2026-12-01, owner chose "B"). (6) When a node has three or more
  wired exec outputs and each ends at a terminal node (no wired exec output, no wired data input),
  directly or through a reroute fed only by that node, each terminal sits on its top pin's row,
  stepping right where it would overlap; the reroute sits one cell out on that row. Skipped when a
  placed box would land on another node (`GraphFormatter.Experiment.TerminalStaircase`, default 1).
  run51 against run50 (OBSERVED, 18 graphs changed): crossings 18,969 → 18,861; wires under nodes
  1,033 → 1,063 (accepted by the owner); bent main wires 365 → 361; width 3,920,153 → 3,927,165;
  C1 0; press two 0. TESTED-PASS: `TerminalStaircase` (also checks that the prints stack in a
  column with (6) off). `MergeExecRerouteBesideSource` now gives its prints a data input so (6)
  leaves them alone.
- Exec-less input providers (Document, 2026-12-01). `UK2Node::IsNodePure` is false unless a node
  class overrides it, and macro instances do not, so a macro with only data pins (`BPC_ActorHover`
  `Get Mouse Trace Vectors`) was a loose start node with its own section. (7) A node with no wired
  exec pin and a read data output is laid out as an input of its reader (not reroutes, not
  Preserve). run52 against run51 (OBSERVED): crossings 18,861 → 18,865; wires under nodes 1,063 →
  1,055; height 3,602,248 → 3,581,664 (32 graphs shorter, none taller); width 3,927,165 →
  3,922,975; bent main wires 361; C1 0; press two 0. `BPC_ActorHover__EventGraph` crossings 47 → 81:
  the macros share a column with the `Select` nodes they feed (accepted by the owner, render
  `tmp_renders/actorhover_ah2.png`). TESTED-PASS: `ExeclessMacroIsInput` (fails with the old
  condition). Suite 242 of 251 pass, the same 9 fail.
- Reroutes stay in their comment (Document, 2026-12-02, owner chose option 1). Defect: the authored
  reroute placers (`PlaceAuthoredKnotNets`, `PlanRerouteLane`) walk rows until one is a cell clear of
  every node across the wire's width; in a dense section that row is past the section, and the comment
  split then boxed the reroute alone (`BP_TheLight`: 3 reroutes 2,300 units above their readers). (8)
  When every wire end is a member of one comment group (split pieces count as one), the lane must lie
  in that group's rows, widened to just under the split gap, and out of the comments nested in it that
  hold none of the ends; otherwise the in-band row with the fewest defects (then nearest the ends) is
  taken. Where the reroutes are now is compared once, at the end, so press two decides the same
  (`GraphFormatter.Experiment.RerouteStaysInComment`, default 1). Not covered: a wire end in no
  comment (both `BPC_StarrySkyZoom` graphs, `BP_GYM_AnalogicInteractions_Character`,
  `VM_Ship_Data.GetPilotingCheckResult`) and `VM_Ship_Data.VisitFeature` (1 reroute 63 units below
  its ends, still boxed alone; cause not traced). run63 against run52 (OBSERVED, 2,471 graphs): reroutes in a box holding none of their ends
  11 -> 7; outside the box holding all their ends 4 -> 0 (`tmp_renders/outside_home.py`); crossings
  18,865 -> 18,829; wires under nodes 1,055 -> 1,047; bent main 361, backward exec 77, press two 0.
  Tidy (`tidy_v2x_default`): identical to `tidy_v2u_default`. Dropped on the way: a band of the
  members' rows only, or one cell wider, moved lanes that were already in the box
  (`DS_HoveredActor.SetNewHoveredObject`, Tidy bent +5). TESTED-PASS:
  `K2Corpus.RerouteStaysInComment.TheLight` (3 with the switch off, 0 on, press two stable). Suite
  255 pass, the same 9 fail.
- No reroute-only comment pieces (Document, 2026-12-03, owner "apply"). Correction to the "not
  covered" list above: all 7 remaining cases had one cause. An authored reroute was a member of a comment
  (by its rectangle or its member list) and moved next to its other wire end; the comment split then
  made a new comment holding only that reroute (`VisitFeature`: "`Comment_0` became 2 comments",
  piece `Comment_4` 176x160 around `K2Node_Knot_1`). (9) A split slice that holds only reroutes does
  not become a comment: those reroutes leave the comment's members (the stored member list is
  rewritten), and the parent comments are sized again from what the kept slices cover, else the parent
  shrinks 64 units on press two (seen in run64). Switch
  `GraphFormatter.Experiment.SplitDropsRerouteOnlyPieces`, default 1. run65 against run63 (OBSERVED,
  2,471 graphs): reroutes in a box holding none of their ends 7 -> 0; every scorecard report total
  identical; comments 670 -> 665; partial comment overlaps 0; only 5 graphs change, comment boxes only;
  press two reports a change only in `BP_AdvInt_Dial.EventGraph`, as in run63. Tidy
  (`tidy_v2y_default`): identical to `tidy_v2x_default`, block rule 538/538. TESTED-PASS:
  `K2Corpus.SplitDropsRerouteOnlyPieces.VisitFeature` (1 with the switch off, 0 on, press two changes
  no node and no comment box). `RerouteStaysInComment.TheLight` now turns this switch off, because
  this rule alone also removes its defect. Suite 255 pass, 10 fail (the 9 known plus `TheLight`
  before that fix; the 9 have the same assertion lines); `TheLight` then passed alone.
- `run27` stopped at asset 411 of 986: the editor ran out of memory (page file full; two `clangd`
  processes held 55 GB). run28 is the rerun of that build.

## Owner conventions: Target inputs and reroutes (2026-11-29)

Stated by the owner. Target inputs and the input direction rule are implemented in Document
(2026-11-29); for reroutes only authored data lanes are (below). Measured by
`scorecard_metrics.conventions()`.

- **Inputs keep their direction (owner, 2026-11-29).** The execution node splits its inputs: the
  Target (`self`) input goes above, every other input below (R6). Every deeper input continues in
  the direction of the input it feeds: everything feeding a Target input stacks further up, and
  everything feeding a lower input, its own Target input included, stacks further down. Implemented
  in the Document stack packer: the adapter marks the `self` pin (`FPortSnapshot::bSelfTarget`);
  `FLayoutBuilder::StacksAbove` gives each input its direction; `PackStackChildren` packs rows in pin
  order nearest the node first, left-aligned, one microgrid apart. A row below starts on the first
  grid line at least a microgrid below what is above it; a row above has its top on the last grid
  line that leaves it a microgrid above what is below it. Execution rows reserve the upward extent
  (`FVertexState::Above`). Tidy (Preserve) does not apply it. Superseded first version (run10/11):
  the input's own Target input went above it even inside a lower stack, which crossed its wires
  (`BP_KeeperPawn.HasGravity`).
- **Target-wire crossings are not counted.** A Target input above its reader must cross the other
  wires entering that reader below the Target pin (the execution wire, the other inputs). The
  readability measure skips a crossing between a Target input wire (`IsTargetInputWire`) and any
  other wire into the same node, on both the authored and the candidate graph, in the gate and in
  the corpus tests' independent measure.
- **Reroute column.** The reroute next to a node is vertically aligned with that node's input pins.
- **Reroute lane side.** A reroute lane runs below the nodes it spans, to avoid crossings; above
  when it carries a Target (`self`) value, matching where Target inputs sit. (Confirmed by owner.)
- **Reroute clearance.** Reroutes and their wires keep at least one grid cell clear of every node and
  input they span. (Confirmed.)
- **Reroute grid.** A reroute's centre sits on a grid line. (Confirmed.)
- **Reroute straightness.** Runs stay straight; extra reroutes may be added to get around a
  complicated graph, only when adding reroutes is allowed. With reroutes off, a wire that passes
  intermediate nodes is accepted. Owner idea, NOT implemented, PROPOSED as an optional formatting
  option: use local variables where available instead of long wires. It adds semantic nodes, which
  the hard invariants forbid today, so it needs its own decision.
- **Authored data lanes (Document, implemented 2026-11-29).** A plain authored data reroute chain
  (every knot has one link in and one out, both ends semantic nodes in scope, the source not a
  stacked input) is one logical edge for the layout core, so its knots are never stacked as inputs.
  After the layout settles, `PlaceAuthoredLaneChains` puts the knots on one grid row at least one
  cell clear of every node in the lane's X span, below the ends (above for a Target pin), not on a
  row an earlier chain uses over the same span; first knot just right of the source pin, last knot
  in the reader's input column, the rest evenly between. If the rendered spline still passes under
  a node, the last knot steps left (up to 112 units), then the lane steps out (up to four free
  rows); otherwise the first free lane is kept with a diagnostic and the gate decides. The router
  treats these wires as reservations. Not covered: chains from a stacked source (that source moves
  under its reader), knots with two or more outputs, execution reroutes, generated routes.
- **Other authored reroutes (Document, 2026-11-29).** `PlaceAuthoredKnotNets` groups knot-to-knot
  connected reroutes (buses, exec reroutes, fan-outs) into nets. A net with one reader first tries
  a straight run on that reader's pin row; a knot that would sit on a node slides left of it, never
  left of the net's source pin (else right of the node). Otherwise the net takes the free grid lane
  (below; above for Target) with the fewest defects, of up to four. Chains from a stacked input
  source are left to the core. The pin row may be off the Y grid: F1 outranks the grid rule.
- **Generated lanes (Document, 2026-11-29).** A forward wire of two or more cells whose direct
  spline passes under a node gets a planned lane (`PlanRerouteLane`, column-edge knots per
  `ColumnReroutes`, capped by `MaxRerouteKnotsPerWire`) that the router reserves. Test:
  `StyleContract.OwnerConventions.GeneratedRerouteLane` (TESTED-PASS).

| Check (violations), first metric version | Authored | run3 | run9 | run11 |
|---|---:|---:|---:|---:|
| Target input not above its reader | 2,777 | 3,895 | 3,919 | 994 |
| Input of a Target input not above | 297 | 340 | 334 | 179 |
| Other input not below any reader | 2,875 | 973 | 862 | 878 |
| Reroute run not straight | 147 | 146 | 145 | 146 |
| Reroute off its target pin's column | 1,650 | 1,276 | 1,272 | 1,263 |
| Reroute lane on the wrong side | 681 | 698 | 718 | 702 |
| Reroute lane within one cell of a spanned node | 984 | 899 | 903 | 913 |
| Reroute knot off a grid row | 2,916 | 2,996 | 2,992 | 3,002 |

Metric change (2026-11-29, with the direction rule): the Target checks now count only Target pins
of execution nodes (a lower input's Target input belongs below), and `input_upstream_not_below`
counts inputs feeding a lower input that are not below its execution reader. Numbers under the two
versions are not comparable.

| Check (violations), direction-aware metric | Authored | run11 | run12 |
|---|---:|---:|---:|
| Target input not above its execution reader | 1,602 | 371 | 366 |
| Input of a Target input not above | 164 | 105 | 95 |
| Other input not below any reader | 2,899 | 882 | 852 |
| Input of a lower input not below | 1,943 | 1,067 | 1,034 |

`run12` = direction rule (OBSERVED): fallback 755 → 722 graphs (37 left it, `HasGravity` among
them; 4 entered); crossings on the 2,453 graphs formatted in both 9,709 → 9,266, readability
penalty 13,936 → 13,735; press two moves nothing. 361 of the 366 remaining Target violations are in
fallback graphs.

`run13` = authored data-reroute lanes, Document only (OBSERVED): fallback 722 → 664 graphs (58
left, none entered); press two moves nothing. `reroute_lane_tight` 919 → 858, `reroute_off_grid`
3,002 → 2,828, `reroute_lane_wrong_side` 709 → 691. On the 2,454 graphs formatted in both:
crossings 9,266 → 9,379 and long wires 377 → 405 (both worse), readability penalty 13,735 →
13,600, overlaps 265 → 256, tight gaps 737 → 710. C1 lines rose 78 → 106, almost all in
`BP_DynamicMeshCarver.EventGraph` (3 → 31), which left the fallback; see Comment membership.

`run15`–`run22` (2026-11-29, OBSERVED, 2,471 graphs): Document no longer compares with the
authored graph (the comparison is a `Report:` diagnostic), so the fallback is never used
(664 → 0 graphs). Press two moves nothing and repeats the same C1 report in every graph (run22).
Split by what run14 did with each graph:

| Metric (after) | 1,790 primary: run14 | run22 | 664 ex-fallback: run14 | run22 |
|---|---:|---:|---:|---:|
| Overlaps | 0 | 0 | 256 | 6 |
| Wires under a node | 148 | 34 | 512 | 886 |
| Tight gaps | 0 | 0 | 710 | 0 |
| Backward exec | 0 | 0 | 107 | 75 |
| Bent spine wires | 1 | 3 | 1,028 | 490 |
| Crossings | 3,676 | 3,837 | 5,703 | 15,165 |
| Long wires | 194 | 233 | 211 | 1,502 |

C1 lines 83 → 893 (run15, no fallback) → 211 (run22, comment split). Of run15's ex-fallback
crossings, 6,884 of 15,364 are between two input wires (deep R6 stacks). The ex-fallback crossings
and long wires are the open Document problem; the eight `K2Corpus.BlueprintModes.Canonical` tests
that compare with the authored graph fail for the same reason (owner decision pending).

`run11` = Target inputs above plus the crossing rule (`run10` was the stack change alone: 1,215
Target violations, fallback 740 → 774). OBSERVED in run11: of the 994 remaining Target violations,
960 are in the 348 graphs the gate sent to the conservative fallback (it does not use stacks), 32
in 29 primary-layout graphs, 2 in one unchanged graph. Fallback use 740 (run9) → 755; 44 graphs
entered it and 29 left (all five `BPA_DeployableBox_*__SwitchFinished` left). Press two moves no
node in any graph. Entering causes, by render: (1) a pure reader inside a lower stack whose own
Target input is placed above it, between it and its owner, so its output and Target wires cross
(`BP_KeeperPawn.HasGravity`; most "adds 1 crossing" rejections); (2) the Target input's own input
is an event output, not a stack, and its wire now passes under a node (`BP_EvaDocking`);
(3) authored reroutes (`SetHazardVisuals` x4, see the run9 note). Case (1) is an open owner
question. Tests: `K2Layout.DocumentRules.R6 Target inputs stack above their node` (7 cases),
`StyleContract.OwnerConventions.TargetInputAboveReader` (real Blueprint, primary layout kept,
press two unchanged), `K2.InputWires` Target-wire case: TESTED-PASS. Suite 207 pass, 2 fail
(`Preserve.ResourceCarrier.CurrentFormattingRepro`, `K2Routing.PlannedPinReconstructionResolvesLiveEndpoints`);
`Preserve.DrinkMeStation.HighRevisionLargeGraph` now passes, a side effect of the crossing rule,
not investigated.

OBSERVED over the same 2,471 graphs (1,713–1,734 rerouted wires). Thresholds are PROPOSED: column
tolerance 32 units, clearance one cell, grid row = knot centre on a 128 multiple. Membership in
"spanned" is by X overlap. Exact pin offsets for pure inputs come from the dump's wire endpoints.

## Comment membership (review)

- Membership is captured **before** planning: Unreal's membership set plus geometric
  containment, as the adapter does today (`IsOriginalCommentMember`).
- Members are placed together where higher rules allow, but a comment is not a rigid block: a
  comment that spans two lifecycle subsections keeps document order.
- If unrelated node B must end up inside a comment's rectangle (higher rule or fixed obstacle),
  the format completes and reports C1 naming the comment and B.
- *Superseded 2026-11-29 (owner decision, see the last bullets):* **B must not become a member on
  the next press.** Because Unreal's membership is geometric, the
  formatter stores the captured member set and the rectangle it wrote in comment metadata (as it
  already does for owned reroutes). The next press uses the stored set while the comment's
  rectangle is unchanged; once the user moves or resizes the comment, geometry wins again.
- *Implemented 2026-11-28 (TESTED-PASS, `Stability.ImperfectOutput.CommentCannotExcludeNode`):*
  the apply-time guard no longer refuses. It reports `C1: comment 'X' encloses non-member 'Y'`
  and `C1: comment 'X' partly overlaps comment 'Z'` on every press. Only the **non-members** are
  stored (`GraphFormatter.CommentNonMembers` = written rectangle + node GUIDs), so an ordinary
  comment keeps pure geometric membership. Package metadata is not transactional; the stored
  rectangle makes Undo, Redo and user edits self-correcting (a mismatch means geometry wins).
- *Implemented 2026-11-28, Document only (TESTED-PASS, `K2Layout.CanonicalReflow.CommentGroupsReadConsecutively`):*
  the adapter passes each comment's members to the core (`FGraphSnapshot::CommentGroups`). Within one
  lifecycle band, subsections that share a comment read consecutively, at the place of the earliest.
  A data-only island, or an unreachable chain (every root has an execution input, so it is not an
  entry and has no band), follows its comment's first entry subsection, across bands. Real entries
  never cross a band. Provider ownership uses the same order.
- Members are still **not** kept together *inside* a subsection, and the fallback ignores this.
  `run8` (OBSERVED): C1 graphs 36 → 35, C1 lines 128 → 126; only `BP_ShelfDecorator` cleared.
  Of the 35 left, 23 use the fallback (it interpolates toward the authored layout) and the 12
  primary ones are: comments spanning two bands (`BP_Triangulator_ToolMode` BeginPlay + EndPlay:
  stays C1 by the band rule), members that are part of one subsection with same-subsection
  neighbours inside (`DS_LightSatResources`, `BP_Tile_InteractablePiece_BASE`), a member below a
  tall branch arm that is not in the comment (`BPC_ShelfDecoratorCarrier.HandlePitchAndYaw`), and
  an authored member knot placed far below its readers (`BP_AdvInt_Crank` x3).
  Fixing these needs placement *within* a subsection, which conflicts with R3/R6/R7 ordering.
- *Implemented 2026-11-29, Document only (TESTED-PASS, `K2Layout.DocumentRules.C1 a comment's
  data-only island stays beside its members`, 2 cases):* a data-only island whose nodes all belong
  to one comment, with no wire to another subsection, is placed beside that comment's members in
  its first execution subsection (below, else right, else above, on the major grid) when the
  members' rectangle, inflated by one cell, then encloses no non-member. Otherwise it keeps its
  own slice and C1 is reported. Cause found in run13: an unwired getter (`Get ToolMesh`) packed
  as its own slice at the document's left edge stretched its comment over a whole subsection
  (22 C1 lines). `run14` (OBSERVED, 2,471 graphs): C1 lines 106 → 83, C1 graphs 29 → 28;
  `BP_DynamicMeshCarver` 31 → 10, `PlacedServiceComponentTests` 2 → 0, no other graph changed;
  all other aggregate metrics and fallback use (664) unchanged; press two moves nothing and
  repeats the same C1 report in all 28. The 10 remaining in `BP_DynamicMeshCarver` are rule
  conflicts, not placement defects: R1 puts `Failure` (pin 0) on the spine, so the comment over
  the `Success` arm spans the Failure arm (7); R6 orders `AppendCylinder`'s inputs by pin, and
  members alternate with non-members (3). `BPC_VolumePawnVFX.RefreshActiveEffects` (1) is the R6
  case too: non-member `Break ST Local VFX` feeds member `integer > integer` and stacks under it.
- *Implemented 2026-11-29, Document only (owner: splitting is fine; TESTED-PASS,
  `StyleContract.OwnerConventions.CommentSplitsAcrossSlices`):* a top-level comment without nested
  comments, whose members fall into vertical clusters at least two cells apart with another node
  between them, becomes one comment per cluster when that encloses fewer non-members. Pieces copy
  text, colour and font; each stores its source comment's GUID (`GraphFormatter.CommentSplitOf`)
  so the pieces stay one reading group on the next press, and its own enclosed non-members.
  Without the shared group key and the gap condition, press two moved nodes in 9 graphs (run19).
- *Closed 2026-11-29 (was OPEN, review 2):* the formatter formats a snapshot, so there is no
  drag to tell apart. **Owner decision:** membership is the graph as it is at format time. A node
  fully inside a comment's rectangle (or in Unreal's member set) is a member; a node outside is
  not. Nodes inside but unconnected to the other members are a grey area (UNKNOWN, not decided).
  `GraphFormatter.CommentNonMembers` is no longer read; apply clears it.
- *Implemented 2026-11-29 (TESTED-PASS, `Stability.ImperfectOutput.CommentCannotExcludeNode`):* a
  comment **grows** around any node the plan leaves inside it (grid-snapped, `K2CommentPadding`).
  Press two would read that node as a member, so press one plans again in memory, before any
  edit, with the absorbed nodes in the layout core's comment groups (at most 4 passes). Comment
  bounds and splits still use the original members. Press one reports `Comment growth: comment
  'X' now encloses 'Y', which was outside it before this format.` instead of C1; press two
  reports neither. C1 remains for overlaps and for growth past the pass limit.
- *Implemented 2026-11-29:* a nested comment may split too. Neighbouring clusters stay one
  comment only if one box around both encloses no more non-members than two boxes do (was: no
  node in the horizontal band between them).
- `run23`–`run26` (OBSERVED, 2,471 graphs, same metrics as run22 for all layout counts):

  | Run | Change | Press two moves | C1 lines (graphs) | Growth nodes (graphs) |
  |---|---|---:|---:|---:|
  | run23 | grow, no re-plan | 2 graphs | 215 (50) | 203 C1 (47) |
  | run24 | + re-plan | 0 | 12 (7) | 232 (47) |
  | run25 | records keep original members | 0 | 9 (6) | 92 (43) |
  | run26 | + nested split, enclosure merge test | 0 | 9 (6) | 71 (38) |

  run24 cascaded: in `BPC_ShelfDecoratorCarrier.HandlePitchAndYaw` and `BP_AdvancedInteract`
  comments grew over most of the graph (renders in `tmp_renders/g24_*`). run26 renders:
  `tmp_renders/g26_*`; owner accepted the `BP_HabBed` two-piece split (`g26_HabBed_after.png`,
  visual review, 2026-11-29). One comment still grows around another comment
  (`HandlePitchAndYaw`: Comment_0's AND expression is an R6 input stack under Comment_2's Branch).

## Subsection order

- **Bands first (owner, review).** `EntryOrder` decides the band; invocation never moves a
  subsection across a band.
- Within a band, Document walks **statically resolved same-graph calls** (custom event or
  function call nodes in the same graph) depth first in each caller's exec order, starting only
  from subsections that **no same-band subsection calls** (review 2), ordered by name, then stable
  key. Starting from every root alphabetically can put a callee before its only caller. Each
  subsection is emitted on first visit only; a second caller or a recursive call does not move
  it. A delegate binding is not an invocation. Calls order subsections; they never join them.
- A call cycle with no outside caller starts at its lowest (name, key) root.
- *Implemented 2026-11-28:* bands, then entry name, then stable key. **Call traversal is not
  implemented**: the layout snapshot carries no call information yet.
- An island with several roots takes the earliest band of its roots and the lowest (name, GUID)
  root as its sort key.
- *Implemented 2026-11-28 (`ResolveComponentRoots`, Document only):* inside one island, roots are
  ordered band, then **the earliest input pin through which they enter a node that another root
  enters through a different pin**, then name and key, so the earlier-pin path through a shared node
  (such as a Timeline) stays straight. Island-to-island order is unchanged.
  Evidence: the four `BP_Ignite*` graphs went back from the fallback to the primary plan (`run6`).

## Style 1: Document (maximum)

- Output is a function of stable node and pin identity, pin order, measured geometry, resolved
  style, entry and call metadata, and captured comment membership. **Authored positions are not an
  input, not even as a tie-break.** Shuffling coordinates or reversing node insertion order
  changes nothing.
- Full crossing reduction inside each subsection; reroutes per `RouteWiresOnFormat`.
- Whole-graph format: the minimum X and minimum Y of the union of semantic-node rectangles
  (inputs included), after S3 shifts, sit at (0, 0). The two minima need not come from one node.
- No fallback, no movement budget. Same input, same output.

## Branches, joins and loops (review 2, PROPOSED, not implemented)

- A node belongs to a branch output only if **every** path from the island's entries to it passes
  through that output (dominance). The node where branches rejoin is a shared continuation,
  placed once and not inside either branch's slice; its height does not push the lower arm down.
  This changes the passing merge assertion in `K2DocumentLayout.Spec.cpp` (merge counted in the
  primary slice); change it only after comparing drawings of a tall shared tail.
- At a join only one incoming exec wire can be straight; the primary spine keeps it.
- A loop is ordered as one unit and then laid out inside. It may need **several** backward wires
  (A↔B↔C needs two in any order); choose a deterministic set. Links never change.
- An irregular multi-entry region gets plain columns, not an invented branch structure.
- Placement uses each unit's outer bounds for columns and slices, but the individual node
  rectangles as wire obstacles: empty space inside a unit is not a node.

## Style 2: Tidy (minimal change)

- **An already compliant graph is not moved**, even if a reorder could remove a crossing.
- When repair is needed, Tidy prefers the repair with the lowest displacement: the sum of
  Manhattan distances of moved semantic nodes in units (micro moves count; nothing is rounded
  away). Ties go to fewer crossings, then stable identity. Reordering nodes inside a subsection is
  allowed as part of a repair (owner).
- Keeps authored subsection order and the first subsection's authored top-left (snapped).
- The solver is heuristic: it *prefers* lower displacement; it does not claim the minimum.
- Pushing every later node right is **not** minimal (review 2): nodes at 0, 5, 6, 8 with gap 2
  cost 2 by pushing right, 1 by moving the second left. Along one axis the minimum is exact and
  cheap (isotonic regression); in 2D the standard tool is VPSC (Dwyer, Marriott, Stuckey 2005).
  Both conventional, **untested here**. VPSC minimises squared displacement; this spec says
  Manhattan: pick one before implementing.

## Tidy from Document (owner "B", 2026-12-01; default on 2026-12-02)

Switch `GraphFormatter.Experiment.TidyFromDocument`: 1 (default) on for Tidy; 0 old Tidy; 2 also
Document (measurement only). Tidy is chosen by turning the project style off; its sections still use
the project `.graphformatter` Document rules.

- **Sections**: each subsection is laid out by the Document rules, then moved as one block so its
  start event sits on the cell nearest its authored place (median offset if it has none). Blocks keep
  the authored top-to-bottom order; a block pushed below another lines its start up with that one's,
  only when both starts are real execution starts. Two kept blocks collide only on node overlap (no
  block clearance), so a clear authored drawing is not pushed.
- **Keep check**: a section keeps the authored drawing unless Document removes a defect (overlap,
  backward exec, bent main wire, wire under a node) and adds no crossing. Judged on plain wires:
  reroutes the formatter generated are ignored, so press two decides the same. A kept section with
  overlaps is pushed apart (down, on the grid) and then pinned.
- **Reroute room**: for each reroute net whose ends are all in one rebuilt block, the lane is placed
  against that block alone first and the block grows to cover it, so the lane cannot land in the next
  block's comment box. Pinned blocks need no room (their reroutes keep the authored drawing).
- **Lone node**: a node without wires inside a comment whose other members are in one block joins that
  block; it never becomes the block's start.
- Each section logs one diagnostic line: defects and crossings, authored and Document, keep/rebuild.

Scorecard, 392 graphs / 60 assets (`touched_3mo/assets_tidy.txt`), OBSERVED:

| Run | Overlaps | Crossings | Bent main | Under nodes | Press two | Time |
|---|---|---|---|---|---|---|
| Authored | 317 | 1,005 | 307 | 167 | - | - |
| Old Tidy (run54) | 276 | 1,025 | 238 | 113 | 65 graphs | 1,931 s |
| Tidy from Document (tidy_v2u_default) | 0 | 1,250 | 282 | 128 | 0 | 2 s |

- Reroutes in a comment box holding none of their wire's ends (`tmp_renders/foreign_knots.py`): 0.
- Movement contract (replaces the old local-movement budget when the switch is on, corpus test
  `VerifyTidyBlockPlacement`): per wired section, the authored top-left start event ends within half a
  cell of its authored X or on another start's X, and never more than half a cell higher. Scorecard:
  538 of 538 anchors pass (`tmp_renders/block_rule_check.py`).
- Accepted trade (owner, 2026-12-02, "accept"): a rebuilt section may add wires under nodes only when
  it removes more overlaps plus bent main wires than it adds (`VerifyReadabilityDoesNotRegress`,
  `bPaidTrade`; logged as an info line). `Preserve.DrinkMeStation` passes under it: unrouted under
  nodes 4 -> 5, overlaps 1 -> 0, bent main wires 7 -> 5; routed under nodes 4 -> 1.
- Tests with the switch on (2026-12-02, TESTED): 254 pass, 9 fail (255 pass after the reroute-in-comment
  test was added), the 9 known failures (7
  `Canonical.*` corpus tests, `Preserve.ResourceCarrier.CurrentFormattingRepro`,
  `K2Routing.PlannedPinReconstructionResolvesLiveEndpoints`). A stricter keep check (no defect kind
  worse) was tried and rejected: under -4 but bent +27, backward +4, crossings +6.
- Displacement is 2.3x old Tidy (3.15 M vs 1.35 M units): the minimal-change aim of Style 2 is not met.

## Routing (review 2)

- Route the most constrained wire first, or allow bounded reassignment of competing lanes; a
  greedy single pass can report a failure where a solution exists.
- **Work budget exhausted** is NotEvaluated; **no route exists** is Violated. Never conflate.
- Audit the installed path (surviving knots and links), not the requested waypoints.
- Mapping `PreserveHumanLayout` to Tidy does **not** keep Preserve's behaviour: Tidy enforces the
  layout constraints that Preserve skipped.

## Experiment switches (2026-12-04, all default 0, not promoted)

Corpus: 2,471 Document graphs, 392 Tidy graphs (`Saved/Scorecard/touched_3mo`). Each run adds
one switch to the set before it. Penalty, crossings, wires under nodes (OBSERVED, scorecard).

| `GraphFormatter.Experiment.*` | Status | Evidence |
|---|---|---|
| `RankLoopBodies=1`, `ExecRerouteInstall=1`, `LaneRetry=1` | TESTED-PASS | corpus + tests |
| `DeepInputsGrowLeft=4` | test passes | widths up to +50%; depth 2-3 worse |
| `MergeReroutes=1` | TESTED-PASS (Document) | off in Tidy (WORKAROUND, press-two shift) |
| `StackFootprintAnchors=1` | TESTED-PASS | `K2Corpus.StackFootprintAnchors` overlaps 3 → 0 |
| `WideInputsGrowLeft=2` | TESTED-PASS | run88 penalty 11,668 (3 was worse) |
| `LeftInputsAlignToPins=1` | corpus only | run85 vs run87 better |
| `NestedCommentsGrowParents=1` | TESTED-PASS | `K2Corpus.NestedCommentsGrowParents.Dial` |
| `BoundEventsFollowBinder=1` | TESTED-PASS | run92 penalty 10,819; delegate rise 48,566 → 17,846 |
| `KnotNetOtherSide=1` (exec guard) | corpus only | run94 penalty 10,633; under 569 → 524 |
| `LanesNearerSide=2` | TESTED-PASS | run98 below |
| `TidyKeepsAuthoredFrames=1` | TESTED-PASS (Tidy) | tidy_v2ah below |
| `LeftInputsExtraGapCells`, `ReadersFollowProviders`, `BranchSlicesMoveTowardSpine` | REJECTED / leave 0 | run86 +83; small; TESTED-FAIL |
| `SharedInputsAtFork=1` | REJECTED / leave 0 | run100 below |
| `LaneChainsStraightFirst=1` | TESTED-PASS | run108 below |
| `StubsClearEndpoints`, `StraightExecStays` | TESTED-FAIL, code removed | run106; run109-110 |
| `UnwiredNodesShareRow=1` | corpus only, no test yet | run116 below |

Scorecard-only switch `CollapseUserReroutes` (0-3) replaces user reroute nets by direct links in
the scorecard copy before formatting. It measures what user reroutes cost; it is not a formatter
rule. Debug `GraphFormatter.Debug.RouteTrace=<stable-key text>` reports every route candidate of
the matching wires and the node or route that blocked each one.

## Experiment results (2026-12-04)

- `LanesNearerSide` (run98 vs run94): a generated lane also tries the rows above its ends and wins
  when it crosses fewer wires, else as many with less travel. Penalty 10,633 → 10,221, crossings
  12,476 → 11,969, under 524 → 467, 19 graphs worse (max +1.5), 129 better; press two 0; C1 0;
  13.0 s vs 12.2 s for the corpus. Mode 1 (wired-pin count, run97) was worse: 10,305, 30 worse.
  **It breaks the owner rule "the lane runs below its ends"**: `reroute_lane_wrong_side` 404 → 615.
  Needs the owner's decision. Test `K2Corpus.LanesNearerSide.PushCommands`.
- `TidyKeepsAuthoredFrames` (tidy_v2ah vs tidy_v2af): a comment around one kept block moves with
  it; each side is the tighter of the user's edge and the padded edge, grown only to hold members.
  Comment overlaps created by Tidy 6 → 0; nodes unchanged; press two 0. The first version (user box
  as drawn, tidy_v2ag) made 4 new overlaps. Test `K2Corpus.TidyKeepsAuthoredFrames.Notifications`.
- Tidy with both (tidy_v2ai vs tidy_v2ah): under 89 → 78, crossings 1,218 → 1,210, bent +2.
- `SharedInputsAtFork` (run100 vs run98): an input read by readers on several branches stacks at
  the fork, not under the first reader. Penalty 10,221 → 10,270, crossings 11,969 → 12,100, under
  467 → 454; backward shared-input wires 445 → 330. Renders: getters land left of or under their
  event; `BP_KeeperPawn` InputHandling crossings 61 → 118. Rejected; code stays, default 0.
- `LaneChainsStraightFirst` (run108 vs run98): an authored data reroute chain first tries a run on
  its reader's pin row and keeps it when no knot sits on a node and no drawn wire passes under one.
  Penalty 10,221 → 10,076, crossings 11,969 → 11,894, under 467 → 440, 65 graphs changed, 4 worse
  (max +0.8), 31 better; press two 0. run111 (current code) reproduces run108 exactly. Tidy
  (tidy_v2aj): no graph changes. Test `K2Corpus.LaneChainsStraightFirst.PickRandomGridLocation`.
- `StubsClearEndpoints` (run106): bent main wires 328 → 395. `StraightExecStays` (run109 = run108,
  run110 worse). Both removed from the code.
- `CollapseUserReroutes` (harness): penalty 10,221 → 9,281 (mode 2), 9,123 (mode 3); under
  467 → 314 / 284. User reroutes are the author's intent; this is a ceiling, not a proposal.
- Suite (2026-12-04 09:15): 268 pass, the 9 known failures, error lines 112 = baseline.
- `UnwiredNodesShareRow` (run116 vs run111): subsections in a row that hold only unwired nodes (often
  the default `Event Tick` / `Event ActorBeginOverlap`) share one row. 186 graphs change, penalty
  10,076 → 10,079 (`Lever_3` +1 wire under a node), press two 0; height below the wired nodes
  82k → 69k. Not in the suite run above.

## Findings for the owner (2026-12-04, not implemented)

- Scorecard counts Target-wire crossings into the same reader (3,387 of 11,969 in run98); the
  gate exempts them (owner convention above). PROPOSED: report them as a separate, exempt count.
- Wires under nodes in run98: 467. 229 end at a multi-link user reroute the router keeps; 145
  end at a user reroute with no diagnostic; 59 hit the routing work budget (106 in run94); 29 no
  diagnostic (mostly staircase graphs); 5 have no channel.
- Terminal staircase (owner "B") puts later Return nodes on the row their wire passes, e.g.
  `BPA_GravityAnchor.CanInteract` penalty 4 → 12. Accepted when chosen; reported, not changed.
- I1 stacks a reader's direct inputs in one column under it; nine inputs of `VectorSpringInterp`
  (`BP_HyperspaceAnomalyInteraction.CalculateSprintAction`) loop back up and cross 27 times. A
  left column for direct inputs, as `WideInputsGrowLeft` does for inputs of inputs, is an option.

## Partial selections (owner, review)

- The selection anchor (snapped top-left of the selected semantic nodes) overrides the style
  anchor, in both styles.
- Selecting a comment adds its captured members to the selection.
- After that expansion, unselected nodes **and comment rectangles** are fixed. An unselected
  comment is never resized; if selected members would leave it, C1 is reported.
- A logical edge with one endpoint outside the selection keeps its existing reroutes and is not
  re-routed; W1 on it is evaluated and reported.
- TESTED-PASS (2026-12-01): `OwnerConventions.PartialSelection`, 6 selections x Document and Tidy
  (Switch alone; one staircase terminal, its exec reroute or its reader left out; a data-only macro
  alone or left out). Each moves 1-6 nodes; unselected nodes stay, links are unchanged, press two
  changes nothing. Routing is off in these cases.
- Tidy corpus (2026-12-01, run54/run55, OBSERVED): `FloatingStartsBesideReader` changes no Tidy
  graph; the other 2026-12-01 rules are Document-only by code. Both runs: press two moves nodes in
  65 graphs, 1,482 overlaps, C1 in 30 graphs. No earlier Tidy run exists to compare against.

## Configuration migration

| Key | New status |
|---|---|
| `Style = Document \| Tidy` | New. |
| `LayoutMode` | Deprecated alias with a diagnostic: `CanonicalReflow` → Document, `PreserveHumanLayout` → Tidy (behaviour differs, see above). In one file `Style` wins over `LayoutMode`; across files the nearer file wins, whichever of the two keys it uses. |
| `SubsectionOrder` | `Lifecycle` honoured (Document). `Authored` deprecated, ignored with a diagnostic; Tidy always keeps authored order. |
| `AlignSubsectionBounds` | Deprecated (S2 is unconditional); `false` reports a diagnostic. |
| `DocumentOrigin` | `GraphOrigin` honoured; `AuthoredFirstRoot` deprecated, ignored with a diagnostic. |
| `InputLayout` | `StackBelowConsumer` honoured; `AboveAndBelow` deprecated, ignored with a diagnostic. |
| `RequireFixedPoint` | Deprecated: stability is a contract, proved by tests, not a runtime switch. |
| `AllowSequenceInsertion = true` | Rejected, as now. |
| Gap keys, `SubsectionDataFlow`, `RouteWiresOnFormat`, `ColumnReroutes`, `MaxRerouteKnotsPerWire`, `EntryOrder`, `DisableFormat`, `InheritParentConfig` | Honoured unchanged. |

Style tests: old keys only, new keys only, both in one file, and an inherited old key overridden
by a child's new key.

## Acceptance tests (written first, run red against the current code)

1. **Atomic apply (H1, H3).** Format a real K2 graph with routing; force a reroute failure after
   an earlier edit succeeded; compare with the pre-format graph **before** any manual Undo
   (positions, links after collapsing owned knots, knot count, comment bounds, dirty flag).
   Separately: successful format plus one Undo restores everything; a no-op on a clean and on an
   already dirty package adds no Undo entry and keeps the dirty flag.
2. **Canonical independence (Document).** Two same-band roots, a shared input read by two
   subsections: shuffle authored coordinates, and separately reverse insertion order; positions
   compared per node identity must be identical. The existing assertion that two same-band roots
   keep authored order (`K2DocumentLayout.Spec.cpp`, R2) is revised deliberately, not treated as a
   regression.
3. **One-press stability on imperfect output.** A blocked selection, a comment that cannot exclude
   a node, a wire over the knot cap: press two makes no node move, no comment resize, no knot
   change, no dirty-state change and no Undo entry, and reports the same violations.
4. **Tidy movement.** Named fixtures: an already compliant graph stays put; a graph with one
   local defect is repaired with the expected moves, strictly fewer than Document on that fixture.
5. **Corpus before deletion.** Per-graph constraint violations on `touched_3mo`, replacement
   against the fixed fallback (`run3`), worst cases inspected. The readability score is a report,
   not a runtime gate.

### Results (`Project.Unit Tests.GraphFormatter.`, 2026-11-28, 195 pass, 3 fail)

Tests live in `Tests/K2StyleContractTests.cpp` (`StyleContract.*`) and
`Tests/K2RerouteRouterTests.cpp` (`K2Routing.*`). These are layout-core and fixture tests.

Scorecard after the ordering change (`touched_3mo/run5` against `run3`, same 2,471 graphs and
settings, OBSERVED 2026-11-28): 125 graphs differ; 75 only in subsection order; of the other
50, 13 net better and 20 net worse on overlaps, wires under nodes, backward wires, tight gaps,
bent spines, crossings. 5 graphs went Formatted → LayoutFailed, all on the comment-capture guard
(the C1 gap). 11 graphs moved from the primary plan to the fallback, 8 the other way.

| Test | Result | Proves / does not prove |
|---|---|---|
| `Atomic.FailureRestoresBeforeUndo` | TESTED-PASS | Injected fatal failure after node moves: positions, links, knots, dirty flag and Undo queue restored before return. Does not install a route first: no end-to-end fixture routes a wire yet. |
| `K2Routing.AppliedRouteRollsBackWithItsTransaction` | TESTED-PASS | An installed route (knots, relinked pins) is recorded in the outer transaction and removed by `Undo(false)`. Router level, not through `FormatInternal`. |
| `Atomic.OneUndoRestores`, `Atomic.NoOpLeavesUndoAndDirtyFlag` | TESTED-PASS | As named, on the unrouted chain fixture. |
| `Atomic.NestedRoutedFormatRefusesBeforeEditing` | TESTED-PASS | Inside an open caller transaction a routed format changes nothing; a node-only format still runs. |
| `Stability.ImperfectOutput.BlockedSelection`, `.WireOverKnotCap` | TESTED-PASS | Press two changes nothing. |
| `Stability.ImperfectOutput.CommentCannotExcludeNode` | TESTED-PASS (2026-11-28, was FAIL) | Press one completes and reports C1 for the 4 enclosed non-members; press two: no change, no Undo entry, same C1 lines; after the user moves the comment, those nodes are members again. One fixture. |
| `DocumentIndependence` shuffled, reversed, swapped roots | TESTED-PASS | Layout-core plans are identical per node under each variant, on one fixture. Not shown for the adapter's fallback path, which still consults authored positions. |
| `DocumentIndependence` indirect input owner | TESTED-PASS | P → Q → early reader and P → late reader: P and Q belong to the early subsection, authored and shuffled. |

Scorecard after the join-order root sort and the C1 change (`touched_3mo/run6`, same assets and
settings, OBSERVED 2026-11-28): LayoutFailed 31 (run3) / 36 (run5) → **0**. Press two moves no
nodes in any of the 2,471 graphs; the 36 graphs with C1 repeat identical C1 lines on press two.
On the 2,423 graphs formatted in both run3 and run6, totals are flat (overlaps 242→241, under-node
635→635, tight gaps 585→588, bent spines 947→942, crossings 7430→7434). On the 31 newly formatted
graphs: overlaps 120→24, under-node 41→25, tight gaps 625→108, crossings 316→362; 24 of them
use the fallback. Against run5: 6 graphs left the fallback (all four `BP_Ignite*`), none entered
it. Against run3: 7 entered (`STT_SearchFor`, `BP_Zipline_PointToPoint`, `WBP_SettingsScreen`,
`STT_RefuelKeeper`, `UT_LabActorReferences`, `WBP_FeatureToggleListItem`,
`WBP_WidgetLibraryExamples`), 11 left. Full suite: 195 pass, 3 fail (the pre-existing ones below).

Authored reroutes in Document (2026-11-29, TESTED-PASS `StyleContract.DocumentIndependence.AuthoredRerouteFollowsLayout`):
the adapter used to keep every user-authored knot at its authored Y in both styles
(`bPreserveAuthoredRerouteChannel`), so in Document a knot could stay thousands of units from its
readers (34 of 1,941 authored knots were > 8 cells away in run8, up to 4,224 units). Now only Tidy
keeps the channel and the X-only column alignment; in Document the core places authored knots like
any node. `run9` (OBSERVED): C1 graphs 35 → 27, C1 lines 126 → 75 (`BP_AdvInt_Crank` x3 cleared);
formatted totals overlaps 266→258, under-node 660→657, bent spines 1067→1056, crossings
7796→7704, long wires 394→379, tight gaps 696→704. Press two still moves nothing.
**Side effect:** 59 graphs moved to the fallback, 40 left it (net +19). All 59 rejections name an
authored knot: the core stacks a data knot below its reader like an input getter, so the wire from
the knot back up to its reader crosses the other stacked inputs (54 wire-under-node, 5 backward
data). Not fixed: a data knot needs its own placement rule (for example on its source's output row).

`run7`/`run8` (comment groups, OBSERVED): status, fallback use and totals on all 2,454 formatted
graphs unchanged from run6 within one unit (overlaps 265→266, bent spines 1066→1067, crossings
7796→7796); press two still moves nothing anywhere; C1 reports identical on press two.
Full suite: 196 pass, 3 fail (pre-existing); 197 pass after the authored-reroute test.

Tests revised deliberately for the rule change: `K2DocumentLayout` R2 same-band order (now entry
name, was authored order) and `K2Layout.CanonicalReflow.VerticalSubsectionsAndMajorGrid` (now
checks stacking for whichever subsection reads first).

Pre-existing failures, unrelated to these tests: `K2Corpus.BlueprintModes.Preserve.DrinkMeStation.HighRevisionLargeGraph`,
`Preserve.ResourceCarrier.CurrentFormattingRepro` (Preserve has no fixed point) and
`K2Routing.PlannedPinReconstructionResolvesLiveEndpoints`. The last one fails its own setup
assertions (the old pins are never invalidated), so it does not exercise pin replacement; it is
a broken fixture, not evidence that a link was lost (review 2).

UNTESTED: a real (not injected) restoration failure; an end-to-end failure after an installed
route and a changed comment (no fixture yet routes a wire through `FormatInternal`); call-order
traversal (not implemented).
