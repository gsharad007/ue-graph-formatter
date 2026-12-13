# Formatting styles: one ruleset, two aims

Status 2026-11-28, third revision: **PROPOSED spec, partly implemented** (H3, Document
independence of authored positions, input ownership; see Results). "Owner" marks decisions of
2026-11-28; "review" marks decisions adopted from the review of the first revision; "review 2"
from the design review of the second.
Supersedes [CANONICAL_REFLOW.md](CANONICAL_REFLOW.md) and Preserve Human Layout once implemented;
[DOCUMENT_LAYOUT_RULES.md](DOCUMENT_LAYOUT_RULES.md) R1-R8 are restated here as constraints.

## Why

Today the formatter builds a layout, compares it with the authored graph ("no new defect"),
and when that comparison fails (729 of 2,471 graphs in `touched_3mo/run`) takes it in small safe
steps. The rules are never stated as conditions the output must meet, so the result depends on
the authored layout and Preserve cannot reach a fixed point. This spec states the rules once, as
constraints on the output, and defines two styles that differ only in their objective.

**Two outcomes, never confused.** Changing what a Blueprint does (H1-H3) is a *failed* format:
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
  keeps its exact endpoint pins. With `CleanUpReroutes` (owner, 2026-12-07) author data
  reroutes count as pass-through too: each real output keeps feeding exactly the same real inputs.
- H2 No semantic node is inserted, removed or reconnected (no Sequence insertion).
- H3 Atomic apply: on any failure the pre-format graph (positions, links, comments, knots, dirty
  flag) is restored **before the command returns**, without relying on the user's Undo. A
  completed format is exactly one Undo entry. A no-op creates no Undo entry and leaves the dirty
  flag as it was. *Implemented 2026-11-28:* on a fatal reroute failure `FormatInternal` ends its
  own transaction and applies it in reverse with `Undo(false)`, leaving no Undo or Redo entry.
  If that Undo fails (2026-12-07, review item 1), the graph keeps the half-applied format: the
  package stays dirty and the result keeps the counts of what changed.
  Inside a caller's transaction a rollback would also revert the caller's edits, so a format
  **with routing** is refused before any edit (review 2). Node-only formats cannot fail fatally
  and still run nested. No in-repo caller formats inside its own transaction today.

## Layout constraints (met, or reported)

| # | Constraint | Config |
|---|---|---|
| S1 | A subsection is an exec-connected island with its roots. An input belongs to the subsection of its **earliest reader, direct or through other inputs** (review 2), in the subsection order decided from exec islands **before** inputs are assigned, so ownership cannot change the order that decided it. Never by authored position. Within the owning subsection it stacks under its reader with the lowest pin order, then stable key. Data-only islands follow all subsections. | |
| S2 | Subsections stack top to bottom, each a whole slice (inputs included), top-left on the major grid, with a shared left edge **before S3 shifts**. A later one starts on the next `SubsectionGapCells` line (from the first subsection's top) at least `SubsectionMinGapCells` below the previous one; with 0, `SubsectionGapCells` below it. | `SubsectionGapCells` (4), `SubsectionMinGapCells` (2) |
| S3 | A subsection that reads a value from another moves right of it; in a loop between subsections only wires pointing up the page stay backward. Delegate wires (event to Bind node) move nothing unless `BoundEventColumn = BeforeBinder`. | `SubsectionDataFlow`, `BoundEventColumn` (Origin) |
| F1 | Exec flows left to right in columns; the primary spine (first linked exec output in pin order) has exec pins aligned horizontally. | |
| F2 | Each non-primary branch or sequence output gets its own slice, `BranchSliceGapCells` below the earlier siblings' pieces it overlaps in X (`BranchSliceFit` 2, tentative since 2026-12-09). | `BranchSliceGapCells` (2 in `Labrador/.graph-format`) |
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

1. H1-H3.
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
  too): `CanSocketHeldItemInTarget` bent main wires 11 -> 0, wires under nodes 0. Press two moves
  nothing. Against run26: wires under nodes 920 -> 895, crossings 19,002 -> 19,730, long wires
  1,735 -> 1,933. Corpus F1: 52 bent wires in 12 assertions -> 8 in 8. Suite 209 pass, the same 10
  fail.
- `run30` (OBSERVED, corrected rule, 2,471 graphs, against run29): bent main wires 517 -> 491,
  crossings 19,984 -> 19,448, long wires 1,964 -> 1,691, wires under nodes 896 -> 992. Press two moves
  nothing. The increase is mostly non-spine exec wires (137 -> 185, `tmp_renders/through_diff.py`):
  the shorter arm's wire to the merge now passes the straight arm's nodes, and the router leaves
  it direct. `CanSocketHeldItemInTarget`: 0 bent, 0 under nodes.
- Router findings (OBSERVED, `tmp_renders/through_reasons.py`, 564 wires under nodes in run31):
  240 sit at an authored multi-link reroute the router will not touch; 244 ran out of the per-wire
  work budget (1,000,000 split over every wire in the graph). A broad-phase box test (2026-11-30,
  `K2RerouteRouter.cpp`, same results within budget) cut exhausted wires 1,555 -> 1,444 and changed
  one graph. A 10x budget on the 30 worst assets: exhausted 659 -> 268, wires under nodes 370 -> 369,
  +0.8 s over 346 graphs; the freed wires mostly end as "No deterministic routing channel". The
  limit is the candidate shapes (one lane above or below everything in the wire's X range), not
  the budget. Default budget unchanged.
- Input ownership fix (2026-11-30, `K2LayoutCore.cpp` `BuildInputStacks`). Defect: an input read
  only by other inputs stacked under the one with the smallest key, and an input with a direct
  late reader ignored an earlier indirect one (`BPC_SoftRevealSource`: `GetComponentByClass` under
  the 11th column, wires back to the 2nd). Now each input takes its earliest reachable execution
  reader and stacks under the reader one hop closer. TESTED-PASS: `K2Layout.DocumentRules` two new
  cases (input read only by inputs; late direct vs early indirect reader), press two stable. Suite
  213 pass, the same 10 fail. `run32` against run31 (OBSERVED): backward input wires 9,780 -> 9,619,
  their length 15,872 -> 14,828 cells, crossings 19,448 -> 19,210, long wires 1,691 -> 1,663, wires
  under nodes 992 -> 985; press two moves nothing. Worse: `BP_GYM_AnalogicInteraction_Lever_3` (an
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
  fail. `run33` against run32 (OBSERVED): bent main wires 490 -> 395, graphs with relaxed blocks
  12 -> 5, crossings 19,210 -> 19,186, wires under nodes 985 -> 988; press two moves nothing.
- Branch-slice experiments (2026-11-30, then default OFF; correction: since 2026-12-01 `A'` and
  `step 1` default 1, see "Defaults (2026-12-01)" below; `B` is now `BranchSliceGapCells = 2`). `A'`
  = `GraphFormatter.Experiment.BranchSlicesClearOverlapOnly` (slices move apart only where they
  overlap; a join is a node entered from outside the arm and its ancestors). `B` =
  `--rule BranchSliceGapCells=1`. `step 1` = `GraphFormatter.Experiment.JoinLanesTowardSpine`
  (lane order constraints put a join's lane on the spine side). `Lever_3.OnStopInteraction`
  height 4,390 -> 1,958 with all three, the four `Set Speed` tops on one row (OBSERVED); step 1
  alone makes it taller (5,030). Corpus (OBSERVED, 2,471 graphs):

  | Run | Config | Under nodes | Bent main | Crossings | Long wires | Press two changes |
  |---|---|---:|---:|---:|---:|---|
  | run33 | default | 988 | 395 | 19,186 | 1,662 | 0 |
  | run34 | A' + B | 1,089 | 393 | 18,998 | 1,203 | 2 graphs |
  | run35 | B | 1,055 | 399 | 18,980 | 1,317 | 2 graphs |
  | run36 | step 1 + A' + B | 1,082 | 389 | 18,978 | 1,197 | 2 graphs |
  | run37 | run36 + press-two fix | 1,082 | 389 | 18,978 | 1,197 | 0 |

  Overlaps 6, backward exec 76, fallbacks 0 in all five. C1 graphs 20 in run34-37 (open).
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
  OBSERVED: run39 (slices on) C1 graphs 20 -> 4; run40 (default) 7 -> 3; press two changes 0 in
  both; other totals within 0.5%. New in run39: `BP_LightSatDamageFusebox`.
- Correction (2026-12-01): the `Fusebox` boxes were stretched by user reroutes, not router ones.
  Fix 2 compared member boxes 3 units apart; the applied boxes are snapped outward to the grid and
  overlapped by 16. Fix 2 now compares snapped boxes and counts touching as overlap (as C1 does);
  the decision is `FindCommentFrameShift` in `K2/K2CommentFrames.cpp`. OBSERVED: run41 (slices on)
  C1 graphs 4 -> 3, run42 (default) 3; press two changes 0; all other totals equal to run39/run40.
  The 3 left predate this work (in run33); `BPC_ActorHover` is two comments side by side on one
  spine (left/right overlap), which neither fix handles. Router reroutes are not comment members
  when boxes are sized (INFERRED from `ComputeCommentBounds` running before routing; not tested).
  TESTED-PASS: `K2.CommentFrames` (8 cases) and `K2Layout.DocumentRules` "C1 branch slices keep
  comment boxes apart" (3 cases; each checks the defect with the comment margin 0). Suite 228
  pass, the same 10 fail.
- Defaults (2026-12-01, owner request): `BranchSliceGapCells` 4 -> 1 (`.graph-format`), and
  both slice switches default to 1 (`0` turns each off). run43 (defaults) equals run41 on every
  total; against run42 (old defaults): crossings 19,159 -> 18,967, long wires 1,672 -> 1,206, C1
  graphs 3 -> 3, press two changes 0 (OBSERVED).
- Side-by-side comment boxes (2026-12-01). When no horizontal line separates two overlapping
  comments, the box that starts further right moves right whole cells, with every node right of
  its left edge in the rows of the two comments' layout components; members of the left comment
  stay (`FindCommentFrameSideShift`). Skipped when a moved node would land on a node that stays,
  a third comment would have members on both sides of the cut, or a new overlap would appear.
  Both shifts now check the boxes the comment split will draw: `SplitCommentSlices` is the one
  split rule, used by the shift check and by the split itself; generated reroutes are not
  members. Without this the check saw unsplit boxes and moved 28 graphs by up to 6,144 units
  (run44, discarded). run45 against run43 (OBSERVED): C1 graphs 3 -> 0, press two changes 0,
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
  (OBSERVED, 2,471 graphs): width 3,974,538 -> 3,920,153; wires under nodes 1,075 -> 1,033; bent
  main wires 388 -> 359; long wires 1,207 -> 1,154; crossings 18,967 -> 19,083 (+86 in
  `WBP_CC_ShipInfo__CF_PilotingSkillDescriptor`, +37 in `BP_TheLight__EventGraph`); backward exec
  76 -> 77 (`Lever_4`); C1 0; press two 0. TESTED-PASS: `ExecRerouteTakesNoColumn`, DocumentRules
  "unwired exec input". Suite 239 pass, 9 fail (the known list less `WorldItem`).
- Merging exec reroutes (2026-12-01). In run48, wires merging into one reroute caused +89 of
  the +116 crossings (51 graphs): the reroute sat on its reader's row, about 170 units right of
  the source and up to 2,000 below, and the steep curves into it wrapped around each other.
  (5) When every wire into a reroute comes from one node, the reroute sits two grid steps right
  of that node, on the reader's row clamped to the source pin rows, and the knot passes leave it
  there. Skipped when it would land on a node. Wires from different nodes keep (1): the merge
  spot dragged the other wire under a node (`BPC_LightSatCommands`, fi2). run50 against run45
  (OBSERVED): crossings 18,967 -> 18,969 (`WBP_CC_ShipInfo` 62 -> 30); bent main wires 388 -> 365
  (`WBP_CC_ShipInfo` +5: the reroute->Return wires now drop); other totals as run48. Renders
  `tmp_renders/fanin_ship_final.png`. TESTED-PASS: `MergeExecRerouteBesideSource` (fails with
  (5) off). Suite 240 pass, the same 9 fail.
- Terminal staircase (Document, 2026-12-01, owner chose "B"). (6) When a node has three or more
  wired exec outputs and each ends at a terminal node (no wired exec output, no wired data input),
  directly or through a reroute fed only by that node, each terminal sits on its top pin's row,
  stepping right where it would overlap; the reroute sits one cell out on that row. Skipped when a
  placed box would land on another node (`GraphFormatter.Experiment.TerminalStaircase`, default 1).
  run51 against run50 (OBSERVED, 18 graphs changed): crossings 18,969 -> 18,861; wires under nodes
  1,033 -> 1,063 (accepted by the owner); bent main wires 365 -> 361; width 3,920,153 -> 3,927,165;
  C1 0; press two 0. TESTED-PASS: `TerminalStaircase` (also checks that the prints stack in a
  column with (6) off). `MergeExecRerouteBesideSource` now gives its prints a data input so (6)
  leaves them alone.
- Exec-less input providers (Document, 2026-12-01). `UK2Node::IsNodePure` is false unless a node
  class overrides it, and macro instances do not, so a macro with only data pins (`BPC_ActorHover`
  `Get Mouse Trace Vectors`) was a loose start node with its own section. (7) A node with no wired
  exec pin and a read data output is laid out as an input of its reader (not reroutes, not
  Preserve). run52 against run51 (OBSERVED): crossings 18,861 -> 18,865; wires under nodes 1,063 ->
  1,055; height 3,602,248 -> 3,581,664 (32 graphs shorter, none taller); width 3,927,165 ->
  3,922,975; bent main wires 361; C1 0; press two 0. `BPC_ActorHover__EventGraph` crossings 47 -> 81:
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

`run12` = direction rule (OBSERVED): fallback 755 -> 722 graphs (37 left it, `HasGravity` among
them; 4 entered); crossings on the 2,453 graphs formatted in both 9,709 -> 9,266, readability
penalty 13,936 -> 13,735; press two moves nothing. 361 of the 366 remaining Target violations are in
fallback graphs.

`run13` = authored data-reroute lanes, Document only (OBSERVED): fallback 722 -> 664 graphs (58
left, none entered); press two moves nothing. `reroute_lane_tight` 919 -> 858, `reroute_off_grid`
3,002 -> 2,828, `reroute_lane_wrong_side` 709 -> 691. On the 2,454 graphs formatted in both:
crossings 9,266 -> 9,379 and long wires 377 -> 405 (both worse), readability penalty 13,735 ->
13,600, overlaps 265 -> 256, tight gaps 737 -> 710. C1 lines rose 78 -> 106, almost all in
`BP_DynamicMeshCarver.EventGraph` (3 -> 31), which left the fallback; see Comment membership.

`run15`-`run22` (2026-11-29, OBSERVED, 2,471 graphs): Document no longer compares with the
authored graph (the comparison is a `Report:` diagnostic), so the fallback is never used
(664 -> 0 graphs). Press two moves nothing and repeats the same C1 report in every graph (run22).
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

C1 lines 83 -> 893 (run15, no fallback) -> 211 (run22, comment split). Of run15's ex-fallback
crossings, 6,884 of 15,364 are between two input wires (deep R6 stacks). The ex-fallback crossings
and long wires are the open Document problem; the eight `K2Corpus.BlueprintModes.Canonical` tests
that compare with the authored graph fail for the same reason (owner decision pending).

`run11` = Target inputs above plus the crossing rule (`run10` was the stack change alone: 1,215
Target violations, fallback 740 -> 774). OBSERVED in run11: of the 994 remaining Target violations,
960 are in the 348 graphs the gate sent to the conservative fallback (it does not use stacks), 32
in 29 primary-layout graphs, 2 in one unchanged graph. Fallback use 740 (run9) -> 755; 44 graphs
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

OBSERVED over the same 2,471 graphs (1,713-1,734 rerouted wires). Thresholds are PROPOSED: column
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
  `run8` (OBSERVED): C1 graphs 36 -> 35, C1 lines 128 -> 126; only `BP_ShelfDecorator` cleared.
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
  (22 C1 lines). `run14` (OBSERVED, 2,471 graphs): C1 lines 106 -> 83, C1 graphs 29 -> 28;
  `BP_DynamicMeshCarver` 31 -> 10, `PlacedServiceComponentTests` 2 -> 0, no other graph changed;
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
- `run23`-`run26` (OBSERVED, 2,471 graphs, same metrics as run22 for all layout counts):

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
  (A<->B<->C needs two in any order); choose a deterministic set. Links never change.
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
the project `.graph-format` Document rules.

- **Sections**: each subsection is laid out by the Document rules, then moved as one block so its
  start event sits on the cell nearest its authored place (median offset if it has none). Blocks keep
  the authored top-to-bottom order; a block pushed below another lines its start up with that one's,
  only when both starts are real execution starts. Two kept blocks collide only on node overlap (no
  block clearance), so a clear authored drawing is not pushed.
- **Keep check**: a section keeps the authored drawing unless Document removes a defect (overlap,
  backward exec, bent main wire, wire under a node) and adds no crossing. Judged on plain wires:
  reroutes the formatter generated are ignored, so press two decides the same. A kept section with
  overlaps is pushed apart (down, on the grid) and then pinned. A section the routing work budget
  could not measure (authored or Document) is not judged and keeps the authored drawing (review
  item 9, 2026-12-07; diagnostic `keep (not measured, budget)`).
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
| `StackFootprintAnchors=1` | TESTED-PASS | `K2Corpus.StackFootprintAnchors` overlaps 3 -> 0 |
| `WideInputsGrowLeft=2` | TESTED-PASS | run88 penalty 11,668 (3 was worse) |
| `LeftInputsAlignToPins=1` | corpus only | run85 vs run87 better |
| `NestedCommentsGrowParents=1` | TESTED-PASS; default 1 since 2026-12-09 | `K2Corpus.NestedCommentsGrowParents.Dial` |
| `BoundEventsFollowBinder=1` | TESTED-PASS; promoted 2026-12-11 to rule `BoundEventOrder = AfterBinder` (default) | run92 penalty 10,819; delegate rise 48,566 -> 17,846; new10 below |
| `KnotNetOtherSide=1` (exec guard) | corpus only | run94 penalty 10,633; under 569 -> 524 |
| `LanesNearerSide=2` | TESTED-PASS | run98 below |
| `TidyKeepsAuthoredFrames=1` | TESTED-PASS (Tidy) | tidy_v2ah below |
| `LeftInputsExtraGapCells`, `ReadersFollowProviders`, `BranchSlicesMoveTowardSpine` | REJECTED / leave 0 | run86 +83; small; TESTED-FAIL |
| `SharedInputsAtFork=1` | REJECTED / leave 0 | run100 below |
| `LaneChainsStraightFirst=1` | TESTED-PASS | run108 below |
| `StubsClearEndpoints`, `StraightExecStays` | TESTED-FAIL, code removed | run106; run109-110 |
| `UnwiredNodesShareRow=1` | TESTED-PASS | run116 below |
| `StaircaseClearsWires=1` | corpus only; owner decision | run117 below |
| `AuthoredLanesNearerSide=1` | TESTED-PASS; owner decision (lane side) | run118 below |
| `LoopBodySpine=1` | TESTED-PASS | run120 below |
| `ReroutesStayInSlice=1` | TESTED-PASS; small effect | run127 below |
| `SubsectionCadence=2` -> rule `SubsectionMinGapCells = 2` | project style (owner, 2026-12-04) | run138 below |
| rule `BoundEventColumn = Origin` | project style (owner, 2026-12-04) | run137 below |
| `SkipFarSegmentPairs=1` | corpus only; mixed (7 graphs better, 28 worse) | run146 below |
| `DropsClearEndpoints=1` | TESTED-FAIL / leave 0 | run142 below |
| `GutterCorridorRoutes=1` | TESTED-FAIL (press two) / leave 0 | run145 below |
| `ObstructionLikeScorecard=1` (S1a) | corpus only; owner kept as candidate | run156 below |
| `ObstructionLikeScorecard=2`, `SkipFarSegmentPairs=2/3`, `RouteLanesStayInSlice`, `LaneIntervalColoring` | corpus only; no gain or worse / leave 0 | run150-153, run157, run160 |
| `FixedSpineArm=1` (S4) | corpus only; owner kept as candidate | run154, run163 below |
| `FixedSpineArm=2/3` (skip dead-end arms) | corpus only; less gain, flips on edits | run158-159, run164 |
| `AuthoredRootOrder=1` (S5) | corpus only; owner: keep in mind | run155, run165 below |
| `GrowLeftPerChain=1-3` (Target chains stack up / per-chain depth) | corpus only | run170-173 below |

Scorecard-only switch `CollapseUserReroutes` (0-3) replaces user reroute nets by direct links in
the scorecard copy before formatting. It measures what user reroutes cost; it is not a formatter
rule. Debug `GraphFormatter.Debug.RouteTrace=<stable-key text>` reports every route candidate of
the matching wires and the node or route that blocked each one.

## Experiment results (2026-12-04)

- `LanesNearerSide` (run98 vs run94): a generated lane also tries the rows above its ends and wins
  when it crosses fewer wires, else as many with less travel. Penalty 10,633 -> 10,221, crossings
  12,476 -> 11,969, under 524 -> 467, 19 graphs worse (max +1.5), 129 better; press two 0; C1 0;
  13.0 s vs 12.2 s for the corpus. Mode 1 (wired-pin count, run97) was worse: 10,305, 30 worse.
  **It breaks the owner rule "the lane runs below its ends"**: `reroute_lane_wrong_side` 404 -> 615.
  Needs the owner's decision. Test `K2Corpus.LanesNearerSide.PushCommands`.
- `TidyKeepsAuthoredFrames` (tidy_v2ah vs tidy_v2af): a comment around one kept block moves with
  it; each side is the tighter of the user's edge and the padded edge, grown only to hold members.
  Comment overlaps created by Tidy 6 -> 0; nodes unchanged; press two 0. The first version (user box
  as drawn, tidy_v2ag) made 4 new overlaps. Test `K2Corpus.TidyKeepsAuthoredFrames.Notifications`.
- Tidy with both (tidy_v2ai vs tidy_v2ah): under 89 -> 78, crossings 1,218 -> 1,210, bent +2.
- `SharedInputsAtFork` (run100 vs run98): an input read by readers on several branches stacks at
  the fork, not under the first reader. Penalty 10,221 -> 10,270, crossings 11,969 -> 12,100, under
  467 -> 454; backward shared-input wires 445 -> 330. Renders: getters land left of or under their
  event; `BP_KeeperPawn` InputHandling crossings 61 -> 118. Rejected; code stays, default 0.
- `LaneChainsStraightFirst` (run108 vs run98): an authored data reroute chain first tries a run on
  its reader's pin row and keeps it when no knot sits on a node and no drawn wire passes under one.
  Penalty 10,221 -> 10,076, crossings 11,969 -> 11,894, under 467 -> 440, 65 graphs changed, 4 worse
  (max +0.8), 31 better; press two 0. run111 (current code) reproduces run108 exactly. Tidy
  (tidy_v2aj): no graph changes. Test `K2Corpus.LaneChainsStraightFirst.PickRandomGridLocation`.
- `StubsClearEndpoints` (run106): bent main wires 328 -> 395. `StraightExecStays` (run109 = run108,
  run110 worse). Both removed from the code.
- `CollapseUserReroutes` (harness): penalty 10,221 -> 9,281 (mode 2), 9,123 (mode 3); under
  467 -> 314 / 284. User reroutes are the author's intent; this is a ceiling, not a proposal.
- Suite (2026-12-04 09:15): 268 pass, the 9 known failures, error lines 112 = baseline.
- `UnwiredNodesShareRow` (run116 vs run111): subsections in a row that hold only unwired nodes (often
  the default `Event Tick` / `Event ActorBeginOverlap`) share one row. 186 graphs change, penalty
  10,076 -> 10,079 (`Lever_3` +1 wire under a node), press two 0; height below the wired nodes
  82k -> 69k. Test `StyleContract.OwnerConventions.UnwiredNodesShareRow`: off, idle events at y 0 and
  640, start 1,280; on, idle events share y 0, start 640; press two 0.
- `StaircaseClearsWires` (run117 vs run116): no staircase when a terminal would sit on another
  terminal's wire row. 14 graphs change: under 441 -> 412, crossings +53, penalty 10,079 -> 9,968,
  area 1.3-4x in those graphs. `GetAssessmentEffectAsText` reads like the authored column;
  `WBP_CC_ShipInfo.CF_PilotingSkillDescriptor` gets a crossing fan (penalty 16.5 -> 40.5). Owner choice.
- `AuthoredLanesNearerSide` (run118 vs run116): authored data reroute chains get `LanesNearerSide`
  mode 2 (try above, count crossings against the direct paths of the other wires). 45 graphs
  change, 32 better, 7 worse (max +2.7): penalty 10,079 -> 9,856, under 441 -> 387, crossings
  11,894 -> 11,853, press two 0, area unchanged. Same rule question as `LanesNearerSide`. Test
  `K2Corpus.AuthoredLanesNearerSide.SortedByIntegrityLoss`: under 11 -> 3, press two stable.
- Suite (2026-12-04 10:54, with the three switches above): 270 pass, the 9 known failures, error
  lines 112 = baseline. Defaults: run119 = run113 (0 graphs differ).
- `LoopBodySpine` (run120 vs run118): a loop node with body and Completed both wired continues
  straight with the body; Completed takes the slice below (owner review). 27 graphs change, penalty
  9,856 -> 9,816, under 387 -> 383, crossings 11,853 -> 11,808, 14 better, 6 worse, press two 0.
  Worst: `__TEST_BP_Grid_Radial.DrawSphericalGrid` 78 -> 95 (wires from the upper loop cross the
  lower slice). Test `K2Corpus.LoopBodySpine.SortedByIntegrityLoss`: 3 loops, straight off 1, on 3.
- Slice leaks (`tmp_renders/slice_leaks.py`, a Python copy of the core's slice keys): authored
  reroute wires whose drawn path enters a slice that holds neither end. Authored layouts 108 knots in
  67 graphs; run116 124 in 70; run121 107 in 62. Generated lanes: 0.
- `ReroutesStayInSlice` (run127 vs run121): such a lane moves to the nearest clear lane that enters
  no such slice, with at most 2 cells more travel. 2 graphs change, penalty 9,816 -> 9,810, leaks
  107 -> 103, press two 0. Without the travel limit (run122) 16 graphs changed and two exec knots
  went about 4,000 units down (`VM_POIData.GetRisk` 7.8 -> 13.8). Test
  `K2Corpus.ReroutesStayInSlice.DeployablePlatform`: wires through another subsection 1 -> 0.
- Leaking wires in run127 (124): 48 detour round a sibling slice, 48 have an end beside a foreign
  slice, 28 have the foreign slice between their ends (slice order). A lane rule cannot fix most;
  they need a free row between slices or another slice order.
- Rule `BranchSliceGapCells = 2` (run124 vs run121): 244 graphs change, area +2.6%, penalty
  9,816 = 9,816, crossings 11,808 -> 11,744, leaks 107 -> 98 (97 with `ReroutesStayInSlice`, run128),
  press two 0. `VM_POIData.GetFeaturesSortedByIntegrityLoss`: the Array Index lane now runs between
  the Add slice and the For Loop row. Worst: `BP_Installable.EventGraph` 25 -> 31.
- Suite (2026-12-04 13:01, before the two tests above): 270 pass, the 9 known failures, error lines
  112 = baseline.
- Project style (owner, 2026-12-04): `BranchSliceGapCells = 2` in `Labrador/.graph-format`, so every
  slice gap holds one free row. run129 (config) = run128 (rule override), 0 graphs differ.
  `RerouteStaysInComment.TheLight` pins `BranchSliceGapCells = 1`: the two-cell gap also removes its
  defect, so the rule-off case no longer reproduces it.
- Scorecard `Edit=1` (`--edit`): after press two, delete the first linked stacked input by name and
  format again (`edited`). `tmp_renders/edit_moves.py` counts nodes that moved outside the edited
  subsection. The 10 `ABP_Unarmed` Transition graphs share one name, so 9 are skipped (2,462 graphs).
- `SubsectionCadence` (run130 = 2 cells, run131 = 1 cell, vs run129): a later subsection starts on the
  next multiple of the subsection gap (4 cells) at least N cells below the one above. After the edit,
  nodes moved outside the edited subsection: 2,714 (209 graphs) -> 1,732 (127) at 2, 1,600 (134) at
  1; the rest move one step of 512. Area -3.6% / -9.4%; penalty 9,814 -> 9,823 / 10,021; under
  381 -> 387 / 425; press two 0. Mode 1 leaves too little room for lanes. Worst mode-2 graph:
  `DS_LightSatResources.EventGraph` 1.5 -> 9.5 (a delegate wire crosses the subsection above).
- Leaks with the two-cell gap (run129, 118 wires): 44 detour round a sibling slice, 47 have an end
  beside a foreign slice, 27 have it between their ends. A second pass that adds a row only where a
  detouring lane needs one targets the 44 (PROPOSED, not built).
- Suite (2026-12-04 15:46, two-cell gap): 271 pass, the 9 known failures plus `TheLight` (fixed
  above, passes alone); error lines 113 = 112 + that one.
- Project style (owner, 2026-12-04): `SubsectionGapCells = 4` is the line spacing, not the gap. Rule
  `SubsectionMinGapCells = 2` (replaces the `SubsectionCadence` switch): a later subsection starts on
  the next 4-cell line at least 2 cells below the one above, so the gap is 2 to 6 cells. Rule
  `BoundEventColumn = Origin` (default): delegate wires move no subsection, so a bound event starts
  in the origin column; `BeforeBinder` keeps the old shift. run135 (rules set to the old behaviour)
  = run129 and run136 = run130, 0 graphs differ.
- `BoundEventColumn = Origin` (run137 vs run129): 63 graphs change, penalty 9,814 -> 9,834, crossings
  11,741 -> 11,783, under 381 -> 376, knots +107, area -1.9%, press two 0. Entries off the origin
  column 279 -> 203 (`tmp_renders/entry_origin.py`); the rest move for `SubsectionDataFlow` (a read
  value, not a delegate). Worst: `BP_TravelBubble.EventGraph` (delegate wires cross the subsection
  above, under 0 -> 2), `BP_EvaSuit.EventGraph`. `DS_LightSatResources.EventGraph` under 1 -> 0.
- Both rules (run138 vs run129): 528 graphs change, penalty 9,814 -> 9,859, crossings 11,741 ->
  11,856, under 381 -> 382, area -5.4%, press two 0. Nodes moved outside the edited subsection
  2,714 (209 graphs) -> 1,732 (127). Tests: `K2Layout.DocumentRules` R3 minimum gap and bound event specs.
- Suite (2026-12-04 17:00, both rules): 278 pass, the 9 known failures; error lines 111 (113 before:
  the `TheLight` line and one `BP_WorldItemSlot` line are gone, none new).
- Routing budget 4,000,000 (run139 vs run140 = run138 rerun alone, 1,000,000): budget stops 1,196 -> 583,
  "no routing channel" 872 -> 1,443, knots 3,534 -> 3,694, 35 graphs change (20 worse, 2 better),
  penalty 9,859 -> 9,863, under 382 -> 379, press two 0. Format time 14.7 s -> 13.5 s (one run each,
  noise not measured). `BP_TravelBubble` `OnDepthChanged` and `OnAllLevelsLoadedForDepth_Event` delegate
  wires still stop on the budget. Same as 2026-11-30: the candidate shapes limit routing. Default unchanged.
- Route trace (`GraphFormatter.Debug.RouteTrace`, now with budget lines), TravelBubble delegate wires: of
  9,803 units, checking the direct wire against the other wires takes ~7,800 and counting its crossings
  the rest, so no candidate is tried. Most charged pairs are far apart.
- `SkipFarSegmentPairs` (run146 vs run144 = run140): segment pairs whose boxes are too far apart to
  touch or crowd are skipped without a charge; every test result is unchanged. Budget stops 1,197 ->
  15, "no routing channel" 872 -> 1,971, 59 graphs change, penalty 9,859 -> 9,848, under 382 -> 374,
  crossings +15, bent +2, knots +292, press two 0, time 14.7 s -> 14.5 s. run141 = run146. Per graph
  7 better, 28 worse; the total drops on a few large gains (`Lever_4` backward exec wire now loops
  above its row). Freed long data wires that ran beside nodes now get lanes and more crossings
  (`DM_ShipRouteServiceState.ApplyVisitResultRes` crossings 9 -> 13). `BP_TravelBubble` is unchanged.
- `DropsClearEndpoints` (run142 vs run144): router drops sit one channel from the pin, so on a
  grid-aligned node the drop reroute overlaps the node by 5 units and the candidate is rejected; this
  moves the drop clear. Bent main wires 322 -> 610, penalty 9,859 -> 10,495, press two 5 graphs. Rejected.
- `GutterCorridorRoutes` (run145 vs run141): leave along a free row beside the source subsection, cross
  the subsections between in a gap clear of their nodes, enter along a free row beside the target one.
  28 graphs change, under 374 -> 366, penalty 9,848 -> 9,854, crossings +62; press two adds 6 reroutes
  in `BPA_DeployableBox_ResourceNodeHarvester` and `BP_TempLightMeter`. Rejected as is. TravelBubble:
  clear corridor routes are found (best: around the right of the graph, +1 crossing), then the budget
  runs out on later shapes and the router drops them; the Bind nodes sit inside a tall subsection.

## Experiment results (2026-12-05, base run144, all OBSERVED from scorecard runs)

- Base run175 (all new switches 0) equals run144; one graph differs only in a node id.
- S1a (run156): penalty 9,859 -> 9,850, knots 3,534 -> 3,438, 21 better, 3 worse (crank: -4 knots,
  +2 crossings; those wires are routed by the long-data rule, and the router and the scorecard
  count their crossings differently). Mode 2 (run160) changes nothing material.
- S4 (run154): penalty 9,755, under 355, bent 322 -> 353, 55 better, 70 worse. 104 of 174 changed
  graphs make a dead-end arm (an early Return) straight. Mode 2 (run158): 30 better, 36 worse;
  mode 3 (run159) worse than base.
- Exec edit (scorecard `Edit=2`: delete one plain exec node at a branch arm, bridge it; 373
  graphs): nodes moved base 5,813 (60 arm flips), S4 5,289 (0), mode 2 5,606 (49), S5 5,778.
- S1a+S4+S5 (run168 / run169): penalty 9,686, under 345, crossings 11,757, knots 3,357, bent 348,
  93 better, 81 worse, press two 0; data-edit moves outside the edited subsection 1,732 -> 1,521;
  exec-edit moves 5,813 -> 5,054, 0 flips.
- Inputs: with `DeepInputsGrowLeft=4` a reader's deepest chain decides, so a 2-level Target chain
  also grows left (`BPC_ShelfDecoratorCarrier.DoRoll`). `GrowLeftPerChain=2` (run172) keeps Target
  chains stacking up: penalty +13, crossings +21 against run168. All grow-left off (run174, the
  editor default today): crossings 11,757 -> 17,472.
- Loose islands (a pure node whose output feeds nothing): 25 in 21 graphs sit more than 2 cells
  from their band (max 134 cells, `BP_EvaSuit`). S5 moves one into another band
  (`BPC_StarrySkyZoom`).

## Reroute cleanup (owner, 2026-12-07)

- Problem (`BP_InventoryBox` EventGraph, OBSERVED run177/run187): the author chained four reroutes
  in the old column order. After the layout moved the readers, the formatter kept that chain, so
  wires ran from a reroute in a later column back to earlier readers (backward data +700 and +405).
- Rule: `.graph-format` `CleanUpReroutes = true` (project default, owner request). A format that
  routes wires first replaces author data reroute nets by direct links, in the same Undo step, and
  the router then adds reroutes for the new layout. Kept: nets with a commented reroute or a reroute
  with a snapped pin (2026-12-10: removing it cleared the snap, and Restore did not put it back), exec nets
  (the router does not install exec routes), nets with a knot or endpoint outside the selection,
  generated reroutes, and nets whose direct link the schema refuses. Formats without routing and
  Tidy (project style off) keep every reroute.
- If the format without the reroutes is not applied, the reroutes are put back exactly and the
  graph is formatted with them. A fatal routing failure undoes the whole step.
- UI: toolbar toggle "Clean Up Reroutes" (per user, default on) turns the cleanup off; it cannot
  turn it on where `.graph-format` says false. (Removed 2026-12-09: the file alone decides; see
  "No per-user settings".)
- One-graph harness check (scorecard `CollapseUserReroutes=1`, OBSERVED): `BP_InventoryBox`
  penalty 34.0 -> 20.3, under 5 -> 1, crossings 24 -> 32; no backward wires; one lane per reader
  instead of one shared lane (`tmp_renders/u1_inventorybox_cleanup_zoom.png`).
- Status (2026-12-07, VERIFIED): builds; `StyleContract.RerouteCleanup.*` pass. Corpus run189 vs
  run177 (2,462 graphs): penalty 15,008 -> 14,091, under 1,022 -> 750, crossings 18,848 -> 19,454;
  441 graphs changed, 234 better, 146 worse, second-format changes 1 -> 6. Side effect: one lane per
  wire, so a source pin with several readers got several lanes (161 pins on 2+ rows, was 52). See
  "Shared source lanes".

## Shared source lanes (2026-12-07, default 1 by owner decision)

- Problem (`BP_InventoryBox`, run189, VERIFIED): Event Interact's `PlayerController` fed three lanes
  (y 2048, 2176, 2560); the third ran below the next event's lanes. Cause: a lane is free only if no
  earlier lane uses its row over the same span, even a lane of the same source pin.
- Rule (`GraphFormatter.Experiment.SharedSourceLanes=1`): data wires from one source pin that each
  need a lane share one. The farthest reader's lane is the trunk. Until the second pass below, each
  nearer reader left it from a new tap reroute one grid step left of its input pin; since then it
  leaves from one of the trunk's own reroutes (`LaneBranchKnot`).
- Generated reroutes keep one owner wire. A tap is stored as `GraphFormatter.Taps` on the trunk
  reroute; a later format reads it back and moves the shared reroutes once, with the trunk.
- The formatter gate and the scorecard do not count crossings between wires of one lane net.
- Corpus run192 vs run191 (switch off = run189 on all 2,462 graphs; 2,471 graphs, VERIFIED):
  penalty 14,091 -> 13,798, under 750 -> 714, crossings 19,454 -> 18,842; reroute nodes 5,371 -> 4,751;
  pins on 2+ rows 161 -> 80; 112 graphs changed, 102 better, 8 worse (worst +1.5); second-format
  changes 6 -> 4. Renders: `tmp_renders/v1_inventorybox_shared.png`, `v2_*.png`.
- Test: `K2Corpus.SharedSourceLanes.InventoryBox`. Default 1 (owner, 2026-12-07); 0 gives one lane
  per wire.

## Lane start and event groups (2026-12-07)

- Problem (owner screenshot, `BPC_Interactable_HoldableItemOrPush` EventGraph, OBSERVED run192):
  a generated lane's first reroute sat at the source pin's exit, in the source's own column. Cause:
  a node of another event group, or a wider node of the source's column, reached past the source
  pin, so it counted as a spanned column and was clamped to the first free spot right of the pin.
- Rule: a node makes a lane column only if it starts right of the source pin and belongs to the
  event group (layout component) of the source or the target. The first reroute sits on the input
  edge of the next column.
- Rule: a lane between two nodes of one event group is clear only if its drawn wire enters no other
  event group's box. Without it, run193 (3 graphs) put lanes up to 2,800 units below their ends,
  through two other groups (Holdable crossings 146 -> 323).
- Corpus run196 vs run192 (2,469 graphs, OBSERVED): penalty 13,798 -> 13,536, under 714 -> 644,
  crossings 18,842 -> 18,922, knots 5,132 -> 5,498; 241 changed, 77 better, 43 worse; second-format
  changes 4 -> 3. Worst: `BPA_CommandQueueTest` +10.8 (two wires now take lanes 2,300-4,000 units
  below inside their own group), `BP_LightSatDamageFusebox` +9.0. Most other new crossings are
  wires of one output pin crossing near the pin (`BP_InventoryBox` +12, `BP_Installable` +10).
- Experiment `LaneMaxDropCells=N` (default 0): the lane row lies at most N cells beyond the ends.
  N=16 (run198): penalty 13,523, crossings 18,830, under 649; 6 graphs change vs run196 (the two worst
  above improve, three `__TEST_BP_Grid_Radial` graphs get worse). N=8 (run197): under 707. UNTESTED in
  the editor; owner decides.
- Test regression: `K2Corpus.LanesNearerSide.PushCommands` (switch `LanesNearerSide=2`, default 0)
  fails: the Branch False lane stays below every node. Cause not confirmed.

## Lane fix, second pass (owner review, 2026-12-07)

- Owner (render of run196): single lines split into several, many unexplained reroutes, and a
  branch reroute right beside the next reroute. Trace run200 (`GraphFormatter.Debug.RouteTrace`):
  1. Columns came from every node of the group in the lane's X range, even 2,000 units from the
     lane (`BPC_Interactable_HoldableItemOrPush`: knot x 2032 from a node at y 7552, lane y 5504).
  2. A reader in the trunk reader's column could not tap (the trunk's last reroute feeds only its
     reader), so it took its own lane.
  3. A tap was a new reroute just left of the input; trunk reroutes 58+ units away stayed beside it.
- Rules now: a node makes a lane column only if it lies between the lane row and the wire's ends.
  A reader leaves the lane from an existing trunk reroute; `.graph-format` `LaneBranchKnot =
  PreviousExit` (default, owner) tries the previous column's output-edge reroute first, `NextEntry`
  the one at its own column's input edge; then the other, then earlier ones; own lane last. Over
  `MaxRerouteKnotsPerWire`, a lane keeps its first input edge and output edges spread to fit (R8)
  instead of dropping every column reroute.
- Corpus run203 vs run192 (2,469 graphs, OBSERVED): penalty 13,798 -> 13,466, under 714 -> 634,
  crossings 18,842 -> 18,768; 108 better, 38 worse; pins on 2+ lanes 80 -> 48 (the sample checked
  splits by the Target-above rule); reroute nodes 4,751 -> 4,907; reroute pairs < 84 units apart
  174 -> 42; readers on their own lane 8. Screenshot graph: penalty 84.9 -> 62.4, under 5 -> 0.
  `NextEntry` (run204): penalty 13,476. Renders `tmp_renders/w7_*.png`.

## Lane fix, third pass (review of run203, 2026-12-07)

- Problem (`BPA_DeployableBox_Zipline` EventGraph, run203, OBSERVED): the farthest reader of Cast To
  BP_AdvancedInteract was in another event group, so the trunk ran 6,660 units below the source, and
  `SetSwitchBehavior`, on the source's row, branched from it. Same in RangeExtender, SalvageTether.
- Rule: a shared lane's trunk is the farthest reader in the source's event group (else the farthest
  reader). A branch passes under no node and enters no other event group, as a one-wire lane must.
  Keying lanes by the reader's group instead (run207) gave `BPC_Interactable_WhenHoldingObject` a
  second lane for an unwired slice; rejected.
- Corpus run208 vs run203 (2,469 graphs, OBSERVED): penalty 13,466 -> 13,442, crossings 18,768 ->
  18,719; 5 changed, 3 better (-8.2 each), 1 worse (+0.5). Deep-lane drop (one-row lanes over 1,024
  units beyond their ends, `tmp_renders/lane_health.py`) 113,794 -> 93,814 units. Test:
  `K2Corpus.SharedSourceLanes.ZiplineEventGroup` (red without the rule, green with it).
- Open (OBSERVED, not changed): lanes that drop to the first clear row thousands of units down
  (`BPA_CommandQueueTest` 3,945, `BP_LightSatDamageFusebox` 3,061; both were under a node in run192).
  `LaneMaxDropCells` limits them; the owner decides its default. Reroutes 4,751 (run192) -> 4,910.

## Lane reroutes at branches only (owner, 2026-12-08)

- Owner: a lane starts at the next slice's input pins; other reroutes only where a reader branches.
- Rule (`.graph-format` `LaneReroutes = Branches`; `ColumnEdges`, the code default, keeps every
  column edge): a generated lane keeps its first reroute, its last one (before the trunk reader), and
  the ones a reader leaves from. The lane is one straight row, so no drawn wire changes.
- Corpus run209 vs run208 (2,469 graphs, OBSERVED): reroutes 4,910 -> 2,630; reroutes that neither
  bend nor branch a wire 2,336 -> 56; no graph better or worse; second-format changes 3 -> 3 (same
  graphs). Close pairs under 84 units 42 -> 27. Render `tmp_renders/y1_holdable.png`.
- Experiment `LaneMaxDropCells=16` (run210 vs run209, OBSERVED): penalty 13,439 -> 13,428, crossings
  18,730 -> 18,637, under 632 -> 638; 2 better (`BPA_CommandQueueTest` -11.8, `BP_LightSatDamageFusebox`
  -8.8), 2 worse (`__TEST_BP_Grid_Radial__BuildRadialGrid` +8.0, `OccupyGridLocation` +1.5): their
  wires go back under nodes. Renders `tmp_renders/y2_*.png`-`y4_*.png`. Default stays 0; owner decides.
- Experiment `SharedLaneOneSide=1` (default 0): a pin feeding Target and other pins shares one lane on
  its trunk reader's side, instead of one lane above and one below. run211 vs run209 (OBSERVED):
  penalty 13,305, under 605, crossings 18,650; pins on 2+ rows 49 -> 2; 25 better (Zipline -31.0),
  10 worse (worst `UT_FieldNotifyEventTests_Subobject` +4.0). Render `tmp_renders/y5_zipline.png`.

## Lane depth and upper readers (owner review, 2026-12-08)

- Problem (owner, `BPC_Interactable_HoldableItemOrPush` Event EndInteract, run212): three lanes, one
  per pin (Cancelled, HoveredComponent, PlayerController), dip 360-630 units below their pins and
  climb back across each other. Causes: (1) the row must clear by one cell every node between the
  pins, so `Get PushTime` under the reader pushes it down though the lane ends 170 units before it;
  (2) lanes run below, so Cancelled, whose only reader is above, goes down 630 and up 1,100.
- `LanesNearerSide=2` on this graph (trace, `Trace lane side`): each lane decides alone, in order,
  counting crossings against the other wires' direct paths. PlayerController (12 below vs 2 above)
  and HoveredComponent (11 vs 7) take the two rows above `Call On Interact Hold End`; Cancelled then
  finds only row 2688 above (12 vs 10) and stays below. Penalty 58.4 -> 57.4; the loop moves on top.
- Experiment `LaneClearUnderReroutes=1` (default 0): only nodes within one cell of the lane's own
  reroute run keep the row one cell away. The drawn wire still passes under no node.
- Experiment `LaneUpToUpperReaders=1` (default 0): a lane whose readers all lie above the source pin
  first tries the rows from the pin up to the reader's input, else runs below. A first version that
  also tried rows above the reader (run223/run224) put lanes over whole exec rows: 53 worse.
- Corpus vs run212 (2,469 graphs, OBSERVED): run222 (`LaneClearUnderReroutes`) penalty 13,076 ->
  12,934, under 562 -> 554, crossings 18,507 -> 18,402, 87 better, 9 worse; run225
  (`LaneUpToUpperReaders`) 13,002, under 551, crossings 18,435, 29 better, 5 worse; run226 (both)
  12,860, under 543, crossings 18,334, 105 better, 15 worse (worst `BPA_Flare` +3.5, +10 crossings).
  Second-format changes 1 in each, as run212. Owner graph: penalty 58.4 -> 51.1, crossings 113 -> 93.
  Renders `tmp_renders/z8_endinteract_options.png`, `z9_worst_flare.png`. UNTESTED in the editor.

## Lane bundles and layout placeholders (owner, 2026-12-08)

- Owner: lanes that start at one node and end at the same readers stick together; prefers a layout
  rebuild (placeholder blocks) over a lane-only layer, wants to see both.
- Experiment `LaneBundles` (default 0): lanes from one source node whose readers overlap plan
  together on adjacent rows, rows in the pins' order. 1: up when `LaneUpToUpperReaders` is on and
  every lane feeds a reader above its pin (trunk = that reader), else below; 2: always below.
- Experiment `DataWirePlaceholders` (default 0, `K2LayoutCore` `bDataVirtualChains`): a data wire
  between exec nodes that skips columns gets one zero-size placeholder per skipped column, one chain
  per source pin, ordered by crossings after the exec order is final and aligned to one reader's
  pin where its slot is free; the lane planner tries that row first (`FLaneRequest::PreferredRow`).
  A first cut with one chain per wire stacked five rows over Flow Interaction (Holdable +20.8).
- Experiment `CrossingWeaveDistance=N` (default 0): the gate counts crossings with the weave rule of
  `Docs/SCORECARD.md`. N=32 on top of bundles (run231 vs run228): no graph changes.
- Corpus vs run212, weave-free scorecard counts (2,469 graphs, OBSERVED): current 11,304, under 562,
  crossings 13,264; v1 = options 1+2+`LaneBundles=1` (run228) 11,116, under 543, crossings 13,193,
  100 better, 14 worse; v1 below (run229) 11,114; v2 = v1 + `DataWirePlaceholders` (run237) 11,115,
  under 539, crossings 13,053, knots 2,838, 153 better, 68 worse; vs v1: 86 better, 70 worse, worst
  `BPC_Interactable_Push` +13.8 and `HoldableItemOrPush` +10.8 (placeholder rows below override the
  climb rule). Defaults unchanged (run227: 1 graph differs, only by node ids that change per load).
  Renders `tmp_renders/za_endinteract_versions.png`, `zc_endinteract_v1_v2.png`, `zb_fusebox_versions.png`.
  Suite: 285 pass; fails are the long-standing list (LoomCradleHex, LoomLift, LoomLiftCatWalk,
  LoomModuleItem, ResourceCarrier x2, DrinkMeStation, WorldItemSlot, PushCommands, PlannedPin...).

## Straight wire checks, lane pitch, lane style (owner, 2026-12-08)

- Owner: crossings and wires under nodes are judged on the straight path (pin, reroute centres,
  pin), not the Kismet spline; spline clipping under nodes does not matter. Reroute lanes may pack
  as tightly as pins; that should be a `.graph-format` default, configurable.
- Style keys (code defaults keep today's behaviour; `.graph-format` unchanged so far):
  `WireModel = Spline | Straight` (every formatter check: gate, lane planner, authored reroutes,
  router; drawing and scorecard captures stay spline); `LanePitch = Cell | <units>` (lane rows step
  by the value snapped to the grid step, at least one step; node clearance stays one cell; layout
  placeholders use it as their gap); `LaneStyle = Classic | Layer | Layout` (Layer = v1 =
  `LaneClearUnderReroutes` + `LaneUpToUpperReaders` + `LaneBundles=1`; Layout = v2 = Layer +
  `DataWirePlaceholders`). Placeholders now keep the climb rule (up runs above the spine).
- Scorecard default wire shape is straight (`scorecard_metrics.WIRE_SHAPE`).
- Corpus vs run238 (= run212, 0 graphs differ), straight scorecard, 2,469 graphs, OBSERVED:
  current 10,155, under 874, crossings 7,814, press-two 1; `WireModel=Straight` (run239) 9,662,
  768, 7,869, press-two 3, 127 better, 64 worse; + Layer (run240) 9,457, 738, 7,790, press-two 7;
  + Layout (run241) 9,458, 733, 7,661, press-two 9; Layer + `LanePitch=32` (run242) 9,352, 726,
  7,756, press-two 6, 198 better, 53 worse; Layout + pitch 32 (run243) 9,364, 725, 7,620,
  press-two 8, 237 better, 86 worse. Pitch 32 is the smallest pitch that clears a 24-unit knot.
- Worst graph, all straight runs: `BP_TravelBubble_GateVersion_Deprecated` +31.7 to +33.5, 7-9
  fewer reroutes. A lane's last leg climbs 7,700 units from x 3962 to a reader pin at x 3978; the
  straight leg drifts into the reader's stacked inputs (x 3968). Lanes are rejected and the wires
  fall back to direct diagonals across the graph (under 8 -> 15). Delegate lanes also hit the
  routing work budget. PROPOSED: in straight mode, end a climb with a corner reroute at the pin's
  height (vertical leg, then horizontal into the pin). Not built.
- Owner graph (Event EndInteract): straight alone and Layer put the Hold End lanes above Flow
  Interaction and the Push End lanes below (penalty 41.6 -> 37.4); pitch 32 packs the lower pair
  next to the event. Layout sends the Hold End wires without reroutes across Flow Interaction
  (57.6, crossings 97). The five lanes are not one bundle: bundles group by shared readers.
  Renders `tmp_renders/zd_endinteract_straight.png`, `ze_worst_travelbubble.png`.
- Suite after build: 288 pass, 10 fail, the long-standing list. Press-two rises come from the lane
  rules, not the pitch. UNTESTED in the editor.

## Straight lane fixes and new defaults (owner, 2026-12-08)

- Owner approved: `.graph-format` now sets `WireModel = Straight`, `LanePitch = 32`, `LaneStyle = Layer`.
- Extra reroutes at the EndInteract pins (owner question): the router treats a wire as blocked when
  it enters a node's 48-unit clearance; the lane planner only when it enters the node. Straight, the
  three Hold End wires pass 6 units inside Flow Interaction's clearance, so they get no lane and
  the router steps them with two corner reroutes at x 240 (trace exp244). Spline runs gave a lane.
- Experiment `StraightLaneFixes` (WireModel = Straight only, default 2). Bit 1: a wire inside a
  node's clearance takes a lane. Bit 2: a lane whose last leg cuts a node climbs straight to a
  corner reroute at the reader pin's height; no two climbs share a column over the same rows; tried
  only when no lane without a corner is clear. Bit 4: bit 1 only for pins with another wire under a node.
- Corpus vs run242 (v1, pitch 32, no fix; 9,352, under 726, crossings 7,756), OBSERVED: bit 1
  (run248) 9,501, 726, 7,910, 108 worse; bit 2 (run249) 9,327, 718, 7,769, same 53 worse; 1+2
  (run247) 9,498; 4+2 (run250) 9,399, 57 graphs worse than bit 2 alone. Bit 1 joins all six
  EndInteract wires on three lanes above Flow Interaction, but the branches down to Push End cross
  the Hold End exec wire: penalty 37.4 -> 45.6, crossings 54 -> 66 (`tmp_renders/zf_endinteract_fix.png`).
- New default (run251 = run249; 1 graph differs, metrics equal) vs current editor run238: penalty
  10,155 -> 9,327, under 874 -> 718, crossings 7,814 -> 7,769, 199 better, 53 worse, press-two 1 -> 6.
  Worst stays `BP_TravelBubble_GateVersion_Deprecated` +33: `ClearSelectedGate` ends 21 units left
  of the reader column, too narrow for a 42-unit reroute, so no corner fits. Corners appear in 2
  more graphs than run242 (`DM_POI_Encounter_Algorithms.GetPOIEncounterSkillCheck`: 26.5 -> 24.2,
  crossings 15 -> 28; render `tmp_renders/zh_corner_poi.png`).
- Tests: new `K2Corpus.StraightLaneCorner.GetPOIEncounterSkillCheck` (corner with bit 2, none
  with 0, press two unchanged). `GeneratedRerouteLane` now checks pitch rows; `TheLight` and
  `PushCommands` pin Spline + Cell + Classic for their rule-off controls. Suite: 289 pass, 10
  fail, the long-standing list. UNTESTED in the editor.
- Owner decision (2026-12-08, after the run247 render): `StraightLaneFixes` default 3 (bits 1 and
  2). The trigger removes the step reroutes beside the pins; the shared-lane rule (one lane per
  output pin) then joins readers of one pin. Accepted with its corpus cost: run247 vs run249
  penalty 9,327 -> 9,498, crossings 7,769 -> 7,951, press-two 6 -> 8.

## Branch fit by pieces and lane runs (owner proposal, 2026-12-08; fit 2 default since 2026-12-09)

- Source: the owner's block-fitting idea (Tetris; tidy-tree contours, polyomino packing).
- `GraphFormatter.Experiment.BranchSliceFit` (`FLayoutSettings::BranchSliceFit`). 0: an arm clears
  the lowest placed piece it overlaps in X, measured from its own top. 1: it moves only as far as
  the worst pair of one placed piece and one of its own pieces that overlap in X (one-cell margin)
  needs. Pieces: nodes, wire points, and straight wires whose two ends move with one side. A placed
  node takes the boxes of comments the arm is not in; the arm's own comment boxes clear nodes
  outside them. 2: as 1, without wires. X never changes; arms still only move away from the spine.
- `GraphFormatter.Experiment.LaneReserveKnotRun`: a generated lane holds its row only from its
  first to its last reroute. Another lane on the row stays one cell away, the two straight paths
  may not cross, and neither may pass within half a reroute plus a grid step of the other's run.
- TESTED-PASS: `K2Layout.DocumentRules.R7` "fitted by pieces" (modes 1 and 2): inputs in different
  columns share rows, no overlap, both exec lines straight, second format moves nothing, rule off
  keeps the whole-arm gap; a comment over the upper arm keeps the lower arm two cells below its box.
  Suite (NullRHI): 290 pass, 13 fail (10 long-standing, 3 LiveSlate that need rendering).
- Corpus vs run252 (current default; 0 graphs differ from run247), OBSERVED:
  fit 1 (run253) penalty 9,502 -> 9,498, under 718 -> 709, 22 better, 47 worse, 98 taller, 44
  shorter. Fit 2 (run254) 9,421, under 701, crossings 7,959 -> 7,948, 28 better, 15 worse, 83
  shorter, 0 taller, changed graphs' height -4.7%, press-two 8 -> 8, no new overlap. Lane run
  (run255): 0 graphs change; lanes start at the next column and end in the reader's column, so run
  and pin span almost match. Fit 1 + lane run (run256) equals fit 1.
- Fit 2 best `BP_TravelBubble__EventGraph` 191.0 -> 151.7; worst `STT_SearchFor__SearchForTarget`
  +12.2, under 0 -> 3: the lower arm takes the free row the loop lane used. Renders
  `tmp_renders/zi_fit_travelbubble.png`, `zj_fit_searchfor.png`, `zk_fit_rangeextender.png`.
- INFERRED, not traced: fit 1 is taller because a placed wire counts over its whole X span.
  UNTESTED in the editor.
- Edits (scorecard Edit=1 and Edit=2, the 102 graphs fit 2 changes), OBSERVED: nodes moved after
  deleting one input 1,434 -> 1,491; after deleting one exec node at an arm start 1,819 -> 1,809.
  Subsection tops stay on the 4-cell lines (`PackComponents` runs after the fit).
- Owner decision (2026-12-09, tentative): `BranchSliceFit` default 2. run261 (new default) equals
  run254; suite 290 pass, 13 fail (unchanged list). `LaneReserveKnotRun` stays 0.

## Second format: own reroutes and nested comments (owner request, 2026-12-09)

- Cause (run261, 8 graphs change on press two, none move nodes):
  - 7 graphs: press one leaves a direct wire unrouted (every route adds a crossing). On press two
    the lane reroutes press one made are nodes, so the direct wire counts as blocked and the
    crossing guard is skipped. VERIFIED by trace on 2 graphs; INFERRED on 5.
  - `BP_AdvInt_Dial`: a nested comment grows on press one; its parent is padded on press two.
- Fix (router, no switch): whether a direct wire is blocked, and the near-miss check, ignore
  generated reroutes (`DirectObstacles` in `FK2RerouteRouter::Plan`). Candidate routes still
  avoid them. `NestedCommentsGrowParents` default 0 -> 1 (TESTED-PASS since 2026-12-04;
  owner confirmed 2026-12-09).
- Test: `K2Corpus.SecondFormat.DirectWireIgnoresOwnLanes` (3 graphs). Red with the fix off
  (+10 and +6 reroutes on 2 graphs; third graph name was wrong in that run), green with it.
- Corpus run262 vs run261, OBSERVED: press two 8 -> 0 graphs; penalty, wires under nodes,
  crossings unchanged (9,421, 701, 7,948). Suite 290 pass, 13 fail (unchanged list).

## Fit side effects: lane rows and climbs (owner request, 2026-12-09)

- `STT_SearchFor` (+12.2 with fit 2), VERIFIED by trace: the fit lifts `UpdateColdToHot` 128
  units, so `Get DM_Searchables` sits at y 3712. The shared `Array Element` lane needs a row a cell
  from every node it passes; row 3648 no longer is, the trunk to `Return Node` finds no row, and
  the wire stays straight under 3 nodes. Lanes are planned after layout; the fit cannot see them.
- `DataWirePlaceholders` (layout keeps a row per long data wire) fixes it (37.8 -> 25.5). Corpus vs
  run262, OBSERVED: mode 1 (run267) 9,382, under 697, crossings 7,746, 90 better, 54 worse, worst
  `BPC_Interactable_Push` +21.0; new mode 2, rows kept but not preferred (run268) 9,446, 18
  better, 40 worse. Neither promoted.
- `BP_TravelBubble_GateVersion_Deprecated` (+33 vs run238), VERIFIED by trace: two delegate wires
  climb 8,700 units to readers at x 3968. Every corner tried sits on the reader or in the 21-unit
  gap beside `ClearSelectedGate` (x 3947). Same cause as the 2026-12-08 entry; not the fit.
- New `StraightLaneFixes` bit 8 (default off): when no climb beside the reader is clear, try the
  gaps between the node columns the climb passes, nearest the reader first, three at most.
  Corpus run273 (fixes 11) vs run262, OBSERVED: 9,421 -> 9,383, under 701 -> 692, 3 better, 0
  worse, press two 0. Gate graph 85.5 -> 59.7; one of its two wires still finds no climb.
  Test `K2Corpus.StraightLaneCorner.GutterClimbTravelBubbleGate` (under nodes 12 -> 7, stable).
  Renders `tmp_renders/zl_searchfor_fixes.png`, `zm_gate_gutter.png`.
- `RouteTrace` now also reports lane rows tried, corner refusals and the first blocking node.
- Tests: `PlannedPinReconstruction` fixed in the fixture (the engine's fast pin rebuild skips
  `DestroyPinList`; WORKAROUND destroys the old pins as it does). `LanesNearerSide.PushCommands`,
  VERIFIED by trace: mode 2 keeps the lower lane because it crosses 1 wire and the upper 2;
  mode 1 takes the upper lane. The test's mode-2 expectation needs an owner decision.
- Suite (NullRHI, after all of the above): 293 pass, 12 fail (9 long-standing, 3 LiveSlate).
- Owner decisions (2026-12-09): `StraightLaneFixes` default 11 (gutter climb on);
  `NestedCommentsGrowParents` default 1 confirmed; `LaneReserveKnotRun` kept at 0 for now.
- New default run279 equals run273 (0 graphs differ); suite 293 pass, 12 fail (log count).
  Census of run279, 2,469 graphs, OBSERVED: vs authored 2,044 better, 308 same, 117 worse
  (78 by > 1, 43 by > 5, 15 by > 20); vs run238 200 better, 2,151 same, 118 worse (46 by > 1,
  6 by > 5, 1 by > 10). The 11 worst vs authored were as bad in run212/run238; run3 (with the
  authored-graph veto) beat the authored graph on all 11. Worst: `TestDistanceBetweenNodes`
  32.5 -> 210.5 (under 0 -> 38), cause not traced. The editor shows a 4-second message with no
  button after a format (`Formatter.cpp` `ShowFormatterNotification`); Ctrl+Z undoes it.

## Worse than authored: always format, warn, offer Undo (owner decision, 2026-12-09)

- Owner: always format; when the result is worse than the user's layout, say so and let the user
  undo. The corpus test checks that compare with the authored graph (crossings paid for,
  backward data, bent or misaligned main wires, wires under nodes) are now notes, not failures
  (`NoteAuthoredComparison`). Absolute rules stay failures: no overlap, straight main wires, no
  drawn wire under a node in routed checks, comments wrap only members, links kept, press two.
- Signal, OBSERVED on run285/run286 against the scorecard (2,466 formatted graphs, 117 worse):
  | Rule | Warns | False alarms | Worse caught | Worse by > 20 caught |
  |---|---:|---:|---:|---:|
  | any `Report: compared with the authored graph` line | 561 | ~460 | 101 | 15 / 15 |
  | formatter penalty rises (A) | 101 | 10 | 91 | 13 / 15 |
  | A, or rises over the penalty with pre-cleanup wires under nodes (shipped) | 114 | 11 | 103 | 13 / 15 |
  The formatter's penalty is `ComputeReadabilityPenalty` on its own measurement; with
  `CleanUpReroutes` it measures after author reroutes are removed, so the shipped rule also counts
  the drawn wires under nodes as they were before the cleanup (weight 4 each). Missed worse by > 5
  (5): `BP_Mirror.CheckConnection` +35.0, `STT_LookForResources` +26.8,
  `BP_Tile_InteractablePiece_BASE.UpdateInteractionComponents` +14.8, `Test_PauseMenu` +12.2,
  `BPA_DeployableTool_EntanglementStabilizer.UpdateCapableDeploy` +11.4.
- Code: `FK2FormatResult::ScoresWorseThanAuthored`; a `Report: the formatted layout scores worse
  than the authored graph (...)` line; every format logs `Score: readability penalty authored X,
  formatted Y; drawn wires under nodes A, B.` In the editor (`Formatter.cpp`), a warning with an
  Undo button, 12 s, when Show Layout Notifications is on; Report lines go to the log as warnings.
  Undo runs only while the format is still the top undo step (transaction id); otherwise it says
  the graph changed and points to Undo History.
- Tests: `K2Corpus.WorseThanAuthored.Rule` (7 cases) and `.GravityAnchorCanInteractOneUndo`
  (penalty 6 -> 12, one undo step restores every node). Both pass. The notification and its button
  were not clicked in a running editor (UNKNOWN until tried).
- `LanesNearerSide.PushCommands`: lane mode stays 0 (owner); the test now checks mode 2 is no
  worse than mode 0 (reroutes below every node 2 and 2, wires under nodes 0 and 0).

## Names (owner request, 2026-12-09)

`GraphFormatter.Layout.*` switches are rules in use (on, or a chosen mode); 0 turns one off.
`GraphFormatter.Experiment.*` are off by default; `LaneRulePreset` turns three on for the project.
Old console names are not kept (no config file sets them, VERIFIED by search). Old `.graph-format`
keys still load. Entries above this section use the old names. The console part is superseded by
"Configuration model" below (the same day): the `Layout.*` rules became `.graph-format` keys.

| Old | New |
|---|---|
| `Experiment.BranchSlicesClearOverlapOnly` | `Layout.BranchPathClearsOverlapsOnly` |
| `Experiment.JoinLanesTowardSpine` | `Layout.JoinedNodesOnMainLineSide` |
| `Experiment.FloatingStartsBesideReader` | `Layout.UnwiredExecInputBesideReader` |
| `Experiment.TerminalStaircase` | `Layout.EndNodesOnPinRows` |
| `Experiment.RerouteStaysInComment` | `Layout.AuthoredRerouteStaysInComment` |
| `Experiment.BranchSliceFit` | `Layout.BranchPathPackingMode` |
| `Experiment.NestedCommentsGrowParents` | `Layout.NestedCommentsGrowParents` |
| `Experiment.LaneMaxDropCells` | `Layout.LaneMaxDistanceCells` |
| `Experiment.SharedSourceLanes` | `Layout.WiresFromOnePinShareLane` |
| `Experiment.SharedLaneOneSide` | `Layout.SharedLaneSingleSide` |
| `Experiment.LaneEndAtPreviousExit` | `Layout.LaneEndsAtPreviousColumn` |
| `Experiment.SplitDropsRerouteOnlyPieces` | `Layout.CommentSplitSkipsRerouteOnlyParts` |
| `Experiment.TidyFromDocument` | `Layout.PreserveLayoutUsesReflowRules` |
| `Experiment.StraightLaneFixes` bit 1 / 2 / 8 | `Layout.NearMissWireTakesLane` / `LaneEndsWithCornerReroute` / `CornerClimbInColumnGap` |
| `Experiment.StraightLaneFixes` bit 4 | `Experiment.NearMissLaneOnlyIfSiblingUnderNode` |
| `LoopBodySpine`, `FixedSpineArm`, `RankLoopBodies` | `LoopBodyStaysStraight`, `StraightOutputChoice`, `LoopNodesOwnColumns` |
| `BranchSlicesMoveTowardSpine`, `LaneReserveKnotRun` | `BranchPathPullsTowardMainLine`, `LaneReservesRerouteSpanOnly` |
| `ExecRerouteInstall`, `ObstructionLikeScorecard` | `AllowExecOutputReroutes`, `StrictWireUnderNodeTest` |
| `RouteLanesStayInSlice`, `LaneIntervalColoring` | `RoutesAvoidOtherBranchPaths`, `LaneTakesFirstFreeRow` |
| `AuthoredRootOrder`, `SharedArmMajoritySide` | `KeepAuthoredEventOrder`, `SharedTargetMajoritySide` |
| `GutterCorridorRoutes`, `DropsClearEndpoints` | `RouteThroughGapsBetweenGroups`, `RerouteDropClearsEndNode` |
| `ReadersFollowProviders`, `LaneChainsStraightFirst` | `OrderGroupsByDataFlow`, `AuthoredReroutesTryStraight` |
| `KnotNetBetweenRows`, `KnotNetOtherSide` | `AuthoredReroutesBetweenPinRows`, `AuthoredReroutesTryOtherSide` |
| `BoundEventsFollowBinder`, `SharedInputsAtFork` | `BoundEventAfterBindNode` (rule `BoundEventOrder` since 2026-12-11), `SharedInputUnderBranchNode` |
| `AuthoredLanesNearerSide`, `ReroutesStayInSlice` | `AuthoredReroutesMayGoAbove`, `AuthoredReroutesAvoidOtherBranchPaths` |
| `StaircaseClearsWires`, `UnwiredNodesShareRow` | `EndNodeStepsSkipWireRows`, `UnwiredGroupsShareRow` |
| `LanesNearerSide`, `TidyKeepsAuthoredFrames` | `GeneratedLanesMayGoAbove`, `PreserveLayoutKeepsCommentEdges` |
| `StackFootprintAnchors`, `MergeReroutes` | `UnreadInputNeedsClearStack`, `RerouteExecMergeInputs` |
| `LaneClearUnderReroutes`, `LaneUpToUpperReaders`, `LaneBundles` | `LaneClearsOnlyNearReroutes`, `LaneClimbsToUpperReaders`, `LaneBundlesFromOneNode` |
| `DataWirePlaceholders`, `LaneRetry` | `ReserveRowsForDataWires`, `RetryLanesUntilStable` |
| `BackwardExecStepAllowanceCells` | `BackwardExecGrowthAllowanceCells` |
| `Experiment.CollapseUserReroutes` | `Scorecard.RemoveUserReroutes` |
| `.graph-format` `LanePitch`, `LaneStyle` | `LaneRowSpacing`, `LaneRulePreset` |
| `MaxRerouteKnotsPerWire`, `LaneBranchKnot` | `MaxReroutesPerWire`, `LaneBranchReroute` |
| `BranchSliceGapCells`, `RequireFixedPoint`, `MinimumProviderGapCells` | `BranchPathGapCells`, `RequireStableResult`, `MinimumDataNodeGapCells` |

Unchanged: `SkipFarSegmentPairs`, `CrossingWeaveDistance`, `Debug.RouteTrace`. Help texts use
main line, branch path, event group and lane instead of spine, arm, slice and knot. Settings keep
their property names (saved values) and gain display names: Event Group Spacing, Data Node
Horizontal/Vertical Spacing, Routing Row Spacing, Max Reroutes Per Wire, Long Data Wire Columns.
Check: run287 equals run279 and run286 (0 of 2,469 graphs differ); suite 301 pass, 7 fail (3
LiveSlate need a GPU; 4 BlueprintModes fail absolute rules, as in run284). Test
`GraphFormattingStyle...keys by their names before 2026-12-09` loads every old key.

## Configuration model (owner request "apply 1-5", 2026-12-09)

Superseded the same day by "No per-user settings" below: the editor settings, the
`GraphFormatter.Style.*` console values and `GraphFormatter.Layout.PreserveLayoutUsesReflowRules`
in this section are gone.

Supersedes the console part of "Names" above: the `GraphFormatter.Layout.*` rules are now
`.graph-format` keys. Where each setting lives:

| Place | Holds | Who sees it |
|---|---|---|
| `.graph-format` (checked in) | Every layout rule, 46 keys; `Labrador/.graph-format` lists all of them | Everyone |
| `GraphFormatter.Style.<Key>` console | One key for one editor session; same values as the file, plus 0/1 for false/true; empty or `Unset` = the file decides | The current session |
| `GraphFormatter.Experiment.*` console | Off-by-default measurements | The current session |
| `GraphFormatter.Layout.PreserveLayoutUsesReflowRules` | Whether Preserve Human Layout reads the file at all, so it cannot be a file key | The current session |
| Editor Preferences > Graph Formatter | Per-user toggles and spacings (see "Left open") | One user |

Order, last wins: built-in default, then the editor setting for `CellSize`, `CommentPadding`,
`ObstacleClearance`, `RouteSearchStep`, `LayoutMode` and `MaxReroutesPerWire`, then the file chain
(farthest first), then the scorecard override, then `GraphFormatter.Style.*`.
`GraphFormatter.ShowSettings [/Game/Folder]` prints each key, its value, where it was set, its
default and one line of help, then the K2 editor settings and every set `GraphFormatter.*` switch.

Changes, old names still accepted in files (`(as OldName)` in ShowSettings):

| Before | Now |
|---|---|
| 15 `Layout.*` switches (`BranchPathClearsOverlapsOnly`, ..., `CommentSplitSkipsRerouteOnlyParts`) | File keys of the same name; `BranchPathPackingMode` is `BranchPathPacking` |
| Editor settings cell size, comment padding, obstacle clearance, routing row spacing | Also file keys `CellSize`, `CommentPadding`, `ObstacleClearance`, `RouteSearchStep`; display name "Route Search Step" |
| `LaneRulePreset = Classic/Layer/Layout` | `LaneClearsOnlyNearReroutes`, `LaneClimbsToUpperReaders`, `LaneBundlesFromOneNode`, `ReserveRowsForDataWires` (were `Experiment.*`); the preset still sets them |
| `CleanUpReroutes`, toolbar "Clean Up Reroutes" | `ReplaceAuthoredReroutes`, "Replace Authored Reroutes" (setting property name kept) |
| `Subsection*` keys, `InputLayout = StackBelowConsumer` | `EventGroupOrder`, `EventGroupGridCells`, `EventGroupMinGapCells`, `AlignEventGroupBounds`, `EventGroupDataFlow`; `StackBelowReader` |
| `AllowSequenceInsertion` | Removed: `false` loads with a note to delete the line, `true` is rejected |
| Numbers 0-4 | Names; numbers still work. `BranchPathPacking` Columns/ColumnsAndWires/WholePath, `LaneBundlesFromOneNode` Off/Together/TogetherBelow, `ReserveRowsForDataWires` Off/On/RowsOnly, `StraightOutputChoice` MostNodes/FirstWired/FirstNotDeadEnd/FirstNotDeadEndUnlessShort/FirstUnlessShorterByTwo, `SkipFarSegmentPairs` Off/On/RetryBackwardOrUnderNode/RetryBackward, `StrictWireUnderNodeTest` Off/On/OnAndTryNearWires, `RoutesAvoidOtherBranchPaths` Off/On/OnWithCellClearance, `OrderGroupsByDataFlow` Off/ProviderAboveReader/ReadersFollowProvider, `GeneratedLanesMayGoAbove` Off/LessTravel/FewerCrossings, `PreserveLayoutUsesReflowRules` Off/On/AlsoInCanonicalReflow |
| Settings categories Options, Performance, Legacy Generic Layout | General; "Generic Layout (Non-Blueprint Graphs)" for the layered formatter's settings |

Console behaviour change: a `GraphFormatter.Style.*` value of false now turns a lane rule off; the
old `Experiment.*` switch could only add to `LaneRulePreset`. Check (VERIFIED, 2026-12-09): build,
suite 306 pass and the same 7 fail (5 new style tests), corpus run288 equals run287 (0 of 2,469
graphs differ, 114 worse-than-authored reports as before). Preserve Human Layout has no same-day
corpus baseline; its suite tests pass. ShowSettings has not been run in an editor (UNKNOWN).

Left open: these per-user settings still change Blueprint layout and are not file keys: K2
horizontal, vertical, branch, event group and data node spacings (each the larger of it and the
file's cell gap), ordering sweeps, routing work budget, long data wire columns, route data wires,
Keep Exec Pins In Line When Snapping (`bEnableHybridGridSnap`).

## No per-user settings (owner, 2026-12-09)

Owner: "there should be no per-user settings since this has never been used. also closest
.graph-format up the folder chain should be the final say ... make sure the .graph-format
inherits or can block inheritance similar to .clang-format."

| Place | Holds |
|---|---|
| `.graph-format` chain | Every formatting value, 59 keys; `Labrador/.graph-format` lists all of them |
| `GraphFormatter.Experiment.*` console | Trial code, off by default; ShowSettings lists any that are set |
| Per-user editor config, section `GraphFormatter.StraightenConnections` | Unreal's wire curve values saved by Flat Spline Rendering so it can restore them; not a layout value. (Superseded 2026-12-12: the file key `WireDrawing = Editor \| Straight` decides; Flat Spline is a session-only toggle and writes no config.) |

Lookup: the nearest file from the asset's folder up to the project directory decides; nothing
above the project directory is read. `InheritParentConfig = true` applies the file on top of
the next file up; without it, or with `false`, the file replaces every file above it.
`DisableFormat = true` holds for subfolders until a nearer file sets `false` or replaces the
chain. Tests in `Style.Discovery`: explicit `false` blocks, a middle file stops the chain, a file
above the stop folder is never read, a replacing file under a disabled folder formats.

Removed: the settings page and its saved values; toolbar Replace Authored Reroutes toggle,
spacing box and fallback algorithm list; Auto Detect, Disable Toolbar, Show Notifications
(always on), the K2 on/off switch, the asset type list (now fixed); `GraphFormatter.Style.*`;
`Layout.PreserveLayoutUsesReflowRules`, now `PreserveLayoutMethod = RebuildEachGroup |
MinimalMoves`. New keys: `ColumnGap` (replaces `MinimumColumnGapCells`; only `1` loads, with a
note), `GridSnap`, `CrossingReductionSweeps`, `WorkBudgetPerPass`, `RouteDataWires`,
`LongDataWireColumns`, seven `Generic*` keys. The per-user vertical, branch, event group and data
node spacings (96, 96, 256, 80/48) are gone; at `CellSize = 128` each was below its one-cell floor.

Scorecard and tests vary rules with `FScopedRuleOverride` (`Rules=`, `Mode=preserve` adds
`LayoutMode = PreserveHumanLayout`, `RoutingBudget=` sets `WorkBudgetPerPass`). Each scope now
removes only its own lines; restoring a saved text leaked rules between tests (8 failures).

Check (VERIFIED, 2026-12-09): build; suite 311 pass, same 7 fail (3 LiveSlate need a GPU, 4
BlueprintModes absolute rules); run293 equals run288 (0 of 2,469 differ); Preserve run294 equals
run289 (0 of 392); ShowSettings ran headless and listed 59 keys with file lines. The live editor
toolbar and the Flat Spline Rendering restore were not tried in an editor window (UNKNOWN).

## Bound event order and review fixes (2026-12-11, VERIFIED from scorecard runs)

`BoundEventOrder = AfterBinder` (default; was the `BoundEventAfterBindNode` experiment): an event
bound by a Bind node in another event group comes right after that group. `EntryOrder` keeps the
old place. Owner report: in `BP_GrimReaperHandTool.EventGraph` the bound `OnCleaningHiit_Event`
sat 9,216 units below its Bind node. `K2Corpus...GrimReaperHandTool`: events between Bind node and
event 5 -> 0, largest gap 9,216 -> 1,024, overlaps 0, press two stable.

- new10_EO (EntryOrder) vs new8_DOC: 0 of 2,352 Document graphs differ, so the review fixes
  change no Document layout with the old order.
- new10_DOC vs new10_EO: 41 graphs differ; penalty 8,796 -> 8,389, crossings 7,562 -> 7,219,
  wires under nodes 641 -> 578, wire length -2.3%; overlaps 3 both, press two 0 both, safety
  rejected 0 both. Penalty worse in 5: `BPC_DynamicLoading_TravelManager`, `BPC_LIDA_TravelManager`,
  `BPC_LightSatCommands`, `BP_WorldItemSlot` (under 1 -> 4), `WBP_MainMenuList`.
- Review fix 5b part 3 (skip the straight row when another lane holds it) removed: 4 graphs worse
  (`BPC_CommandQueue.CanAcceptExecution`, `.CanCompleteExecution`, `BPC_ScannableObject.EventGraph`,
  `BP_LighthouseEye.UpdateLook`), 0 better. The blocking lane ended at the same target pin (wires
  merging into one pin) in 3, and in `UpdateLook` the coarse net span overlapped a lane whose
  wire did not. Parts 1-2 (lane distance limit, `RowsFor` epsilon) kept: no corpus change.
- Preserve (new10_PRES vs new8_PRES): 2 of 2,352 layouts differ. `BPC_LightSatCommands.EventGraph`
  from `AfterBinder` (penalty 140.1 -> 137.2, crossings 20 -> 29).
  `WSP_BP_HyperspaceTraversalService.EventGraph` from the review fixes, already in new9_PRES (under
  2 -> 4; a delegate wire finds no lane). Its Tidy sections 0 and 1 swap numbers, so the component
  order changed; which fix did it is UNKNOWN (not bisected). Tidy (new10_TIDY vs new8_TIDY): 0 of
  346 layouts differ.
- Other switch sets (new10 vs new8): A, B, COLR, SO1-SO4, ESW, CWD, WB change exactly the 41
  bound-event graphs; KCE 2 of them; A_tidy and MM 0. OD1 and OD2 (`OrderGroupsByDataFlow`)
  change 13 more; with `EntryOrder` those 13 equal new8 (od1_eo), so they come from `AfterBinder`
  with that experiment, not from the fixes. MM and PRES totals (overlaps, press two, safety) equal
  new8.

## Review fixes, corpus check (2026-12-12, VERIFIED from scorecard runs)

new11 (review fixes) vs new10: DOC, TIDY, PRES, OD2, SO3, EO layouts 0 of 2,352 differ. MM
(`PreserveLayoutMethod = MinimalMoves`) regressed: safety rejected 76 -> 440, 364 graphs
Formatted -> NoChanges, 474 fallbacks tried 0 steps. Cause: the refinement context was rebuilt
without the new wire check shape, so with `WireModel = Straight` it measured its own start as a
spline and called it a regression. Fix: one `FReadabilityRules` value (work budget, cell size,
layout intent, wire shape) with no default constructor; every context copies it whole.
`K2Corpus.FallbackShape` now sets `WireModel = Straight` and requires tried steps > 0 (red 0,
green after). new12 vs new10: MM safety rejected 76, status and zero-step counts equal.

MM still differs in 240 graphs (overlaps worse 8 / better 1, tight gaps 42 / 6, mean displacement
better 142 / worse 97). A/B (new12ab): with the old gap rule (any two pure inputs exempt) MM and
PRES equal new10 (0 of 2,352). So the stacked-input gap fix (exempt only inputs that share a
reader) causes all of it, and the higher authored penalty in 333 PRES graphs (+2 per counted gap).
Decision pending with the owner.

Toolbar: Compare moved into the Format options menu; the toolbar is Format, arrow, Tidy, arrow,
Flat Spline (Blueprint editors) or Format (others).

## Findings for the owner (2026-12-04, not implemented)

- Scorecard counts Target-wire crossings into the same reader (3,387 of 11,969 in run98); the
  gate exempts them (owner convention above). PROPOSED: report them as a separate, exempt count.
- Wires under nodes in run98: 467. 229 end at a multi-link user reroute the router keeps; 145
  end at a user reroute with no diagnostic; 59 hit the routing work budget (106 in run94); 29 no
  diagnostic (mostly staircase graphs); 5 have no channel.
- Terminal staircase (owner "B") puts later Return nodes on the row their wire passes, e.g.
  `BPA_GravityAnchor.CanInteract` penalty 4 -> 12. Accepted when chosen; reported, not changed.
- I1 stacks a reader's direct inputs in one column under it; nine inputs of `VectorSpringInterp`
  (`BP_HyperspaceAnomalyInteraction.CalculateSprintAction`) loop back up and cross 27 times. A
  left column for direct inputs, as `WideInputsGrowLeft` does for inputs of inputs, is an option.

## Whole-corpus review (2026-12-04, OBSERVED unless marked)

- Candidate set (run111) against today's defaults (run113): penalty 15,127 -> 10,076, crossings
  18,829 -> 11,894, under 1,047 -> 440, overlaps 6 -> 0; 611 graphs better, 103 worse; area +2.8%.
  Defaults repeat a press-two change in `BP_AdvInt_Dial` (run113, run119); the candidate set has none.
- Against the authored layouts, run111 scores worse in 86 of 2,471 graphs. Formatted graphs (1,104
  with 8+ nodes) are a median 1.81x taller and 1.25x wider; total height 1.22M -> 2.52M.
- Height: empty full-width bands taller than 2 cells hold 15% of the height in 846 graphs
  (`band_sim.py`, INFERRED: no lane moved). Most are 4-cell subsection gaps (R3). A 2-cell gap
  (run112) cut height to 2.16M but under rose 440 -> 488: lanes need the gap under busy subsections.
  PROPOSED: a gap that is 4 cells only where a lane uses it. It needs a second layout pass and a
  press-two plan for the lanes press one placed; not built.
- Width: 3,329 exec wires have an empty horizontal gap over 2 cells (authored: 509). One cause: a
  rank's input corridor is the widest left stack of any arm in it (`PositionRankColumns`), so every
  arm in that column moves right (`STT_SendBox`: arms 2-3 start about 860 units right). Both
  grow-left switches still pay (run114 without deep: 10,632; run115 without wide: 10,600; with
  both 10,076). PROPOSED: columns per arm after a fork; changes F1, owner decision.
- Crossings, authored -> run111: data wires into one exec reader 347 -> 1,264 (I1 stacks loop back;
  546 pairs are two stacked inputs both looping up), reroute wires 733 -> 1,383, exec wires from one
  source 186 -> 541 (Sequence fans to arms far below; the authored graphs braid the same way).
- Main exec wires bent (run118, 328): 216 enter a join (a node with several exec inputs); joins
  cannot be straight for every input.
- Dead-end user reroute nets (a chain with no reader) become a data island under the graph: 7
  graphs (`BPC_CommandQueue.EnqueueCommand`, 4 knots 1,925 units away). Small; not changed.
- Speed: median 0.003 s, max 0.13 s per graph (run118); not a bottleneck.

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
| `LayoutMode` | Deprecated alias with a diagnostic: `CanonicalReflow` -> Document, `PreserveHumanLayout` -> Tidy (behaviour differs, see above). In one file `Style` wins over `LayoutMode`; across files the nearer file wins, whichever of the two keys it uses. |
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
bent spines, crossings. 5 graphs went Formatted -> LayoutFailed, all on the comment-capture guard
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
| `DocumentIndependence` indirect input owner | TESTED-PASS | P -> Q -> early reader and P -> late reader: P and Q belong to the early subsection, authored and shuffled. |

Scorecard after the join-order root sort and the C1 change (`touched_3mo/run6`, same assets and
settings, OBSERVED 2026-11-28): LayoutFailed 31 (run3) / 36 (run5) -> **0**. Press two moves no
nodes in any of the 2,471 graphs; the 36 graphs with C1 repeat identical C1 lines on press two.
On the 2,423 graphs formatted in both run3 and run6, totals are flat (overlaps 242->241, under-node
635->635, tight gaps 585->588, bent spines 947->942, crossings 7430->7434). On the 31 newly formatted
graphs: overlaps 120->24, under-node 41->25, tight gaps 625->108, crossings 316->362; 24 of them
use the fallback. Against run5: 6 graphs left the fallback (all four `BP_Ignite*`), none entered
it. Against run3: 7 entered (`STT_SearchFor`, `BP_Zipline_PointToPoint`, `WBP_SettingsScreen`,
`STT_RefuelKeeper`, `UT_LabActorReferences`, `WBP_FeatureToggleListItem`,
`WBP_WidgetLibraryExamples`), 11 left. Full suite: 195 pass, 3 fail (the pre-existing ones below).

Authored reroutes in Document (2026-11-29, TESTED-PASS `StyleContract.DocumentIndependence.AuthoredRerouteFollowsLayout`):
the adapter used to keep every user-authored knot at its authored Y in both styles
(`bPreserveAuthoredRerouteChannel`), so in Document a knot could stay thousands of units from its
readers (34 of 1,941 authored knots were > 8 cells away in run8, up to 4,224 units). Now only Tidy
keeps the channel and the X-only column alignment; in Document the core places authored knots like
any node. `run9` (OBSERVED): C1 graphs 35 -> 27, C1 lines 126 -> 75 (`BP_AdvInt_Crank` x3 cleared);
formatted totals overlaps 266->258, under-node 660->657, bent spines 1067->1056, crossings
7796->7704, long wires 394->379, tight gaps 696->704. Press two still moves nothing.
**Side effect:** 59 graphs moved to the fallback, 40 left it (net +19). All 59 rejections name an
authored knot: the core stacks a data knot below its reader like an input getter, so the wire from
the knot back up to its reader crosses the other stacked inputs (54 wire-under-node, 5 backward
data). Not fixed: a data knot needs its own placement rule (for example on its source's output row).

`run7`/`run8` (comment groups, OBSERVED): status, fallback use and totals on all 2,454 formatted
graphs unchanged from run6 within one unit (overlaps 265->266, bent spines 1066->1067, crossings
7796->7796); press two still moves nothing anywhere; C1 reports identical on press two.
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
