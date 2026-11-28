# Formatting styles: one ruleset, two aims

Status 2026-11-28, second revision: **PROPOSED spec, not implemented.** "Owner" marks decisions
of 2026-11-28; "review" marks decisions adopted from the review of the first revision.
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
  when exact exec-pin alignment (F1) requires it.

## Hard invariants (failure, never configurable)

- H1 Topology is unchanged after collapsing formatter-owned reroutes only: every logical edge
  keeps its exact endpoint pins.
- H2 No semantic node is inserted, removed or reconnected (no Sequence insertion).
- H3 Atomic apply: on any failure the pre-format graph (positions, links, comments, knots, dirty
  flag) is restored **before the command returns**, without relying on the user's Undo. A
  completed format is exactly one Undo entry. A no-op creates no Undo entry and leaves the dirty
  flag as it was. *Implemented 2026-11-28:* on a fatal reroute failure `FormatInternal` ends its
  own transaction and applies it in reverse with `Undo(false)`, leaving no Undo or Redo entry.
  Exception: inside a caller's transaction a rollback would also revert the caller's edits, so
  the format reports failure and the caller's Undo remains the recovery path.

## Layout constraints (met, or reported)

| # | Constraint | Config |
|---|---|---|
| S1 | A subsection is an exec-connected island with its roots. An input belongs to the subsection of its **earliest reader in final reading order** (S2 order, then exec order), never to the one nearest its authored position. Data-only islands follow all subsections. | |
| S2 | Subsections stack top to bottom, each a whole slice (inputs included), top-left on the major grid, `SubsectionGapCells` apart, with a shared left edge **before S3 shifts**. | `SubsectionGapCells` (4) |
| S3 | A subsection that reads a value from another moves right of it; in a loop between subsections only wires pointing up the page stay backward. | `SubsectionDataFlow` |
| F1 | Exec flows left to right in columns; the primary spine (first linked exec output in pin order) has exec pins aligned horizontally. | |
| F2 | Each non-primary branch or sequence output gets its own slice, `BranchSliceGapCells` below earlier siblings. | `BranchSliceGapCells` (4) |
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

Ties are broken by stable identity: node GUID, then pin order. Never by authored position in
Document.

## Comment membership (review)

- Membership is captured **before** planning: Unreal's membership set plus geometric
  containment, as the adapter does today (`IsOriginalCommentMember`).
- Members are placed together where higher rules allow, but a comment is not a rigid block: a
  comment that spans two lifecycle subsections keeps document order.
- If unrelated node B must end up inside a comment's rectangle (higher rule or fixed obstacle),
  the format completes and reports C1 naming the comment and B.
- **B must not become a member on the next press.** Because Unreal's membership is geometric, the
  formatter stores the captured member set and the rectangle it wrote in comment metadata (as it
  already does for owned reroutes). The next press uses the stored set while the comment's
  rectangle is unchanged; once the user moves or resizes the comment, geometry wins again.

## Subsection order

- **Bands first (owner, review).** `EntryOrder` decides the band; invocation never moves a
  subsection across a band.
- Within a band, Document starts from the band's roots ordered by name, then node GUID, and walks
  **statically resolved same-graph calls** (custom event or function call nodes in the same graph)
  depth first in each caller's exec order. Each subsection is emitted on first visit only; a
  second caller or a recursive call does not move it. A delegate binding is not an invocation.
- A call cycle with no outside caller starts at its lowest (name, GUID) root.
- An island with several roots takes the earliest band of its roots and the lowest (name, GUID)
  root as its sort key.

## Style 1: Document (maximum)

- Output is a function of stable node and pin identity, pin order, measured geometry, resolved
  style, entry and call metadata, and captured comment membership. **Authored positions are not an
  input, not even as a tie-break.** Shuffling coordinates or reversing node insertion order
  changes nothing.
- Full crossing reduction inside each subsection; reroutes per `RouteWiresOnFormat`.
- Whole-graph format: the minimum X and minimum Y of the union of semantic-node rectangles
  (inputs included), after S3 shifts, sit at (0, 0). The two minima need not come from one node.
- No fallback, no movement budget. Same input, same output.

## Style 2: Tidy (minimal change)

- **An already compliant graph is not moved**, even if a reorder could remove a crossing.
- When repair is needed, Tidy prefers the repair with the lowest displacement: the sum of
  Manhattan distances of moved semantic nodes in units (micro moves count; nothing is rounded
  away). Ties go to fewer crossings, then stable identity. Reordering nodes inside a subsection is
  allowed as part of a repair (owner).
- Keeps authored subsection order and the first subsection's authored top-left (snapped).
- The solver is heuristic: it *prefers* lower displacement; it does not claim the minimum.
- Mapping `PreserveHumanLayout` to Tidy does **not** keep Preserve's behaviour: Tidy enforces the
  layout constraints that Preserve skipped.

## Partial selections (owner, review)

- The selection anchor (snapped top-left of the selected semantic nodes) overrides the style
  anchor, in both styles.
- Selecting a comment adds its captured members to the selection.
- After that expansion, unselected nodes **and comment rectangles** are fixed. An unselected
  comment is never resized; if selected members would leave it, C1 is reported.
- A logical edge with one endpoint outside the selection keeps its existing reroutes and is not
  re-routed; W1 on it is evaluated and reported.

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

### Results (`Project.Unit Tests.GraphFormatter.`, 2026-11-28, 190 pass, 6 fail)

Tests live in `Tests/K2StyleContractTests.cpp` (`StyleContract.*`) and
`Tests/K2RerouteRouterTests.cpp` (`K2Routing.*`).

| Test | Result | Proves / does not prove |
|---|---|---|
| `Atomic.FailureRestoresBeforeUndo` | TESTED-PASS | Injected fatal failure after node moves: positions, links, knots, dirty flag and Undo queue restored before return. Does not install a route first: no end-to-end fixture routes a wire yet. |
| `K2Routing.AppliedRouteRollsBackWithItsTransaction` | TESTED-PASS | An installed route (knots, relinked pins) is recorded in the outer transaction and removed by `Undo(false)`. Router level, not through `FormatInternal`. |
| `Atomic.OneUndoRestores`, `Atomic.NoOpLeavesUndoAndDirtyFlag` | TESTED-PASS | As named, on the unrouted chain fixture. |
| `Stability.ImperfectOutput.BlockedSelection`, `.WireOverKnotCap` | TESTED-PASS | Press two changes nothing. |
| `Stability.ImperfectOutput.CommentCannotExcludeNode` | TESTED-FAIL | Press one refuses (LayoutFailed) instead of completing with C1. |
| `DocumentIndependence` shuffled, swapped roots | TESTED-FAIL | Positions depend on authored positions. Reversed insertion passes. |

Pre-existing failures, unrelated to these tests: `K2Corpus.BlueprintModes.Preserve.DrinkMeStation.HighRevisionLargeGraph`,
`Preserve.ResourceCarrier.CurrentFormattingRepro` (Preserve has no fixed point) and
`K2Routing.PlannedPinReconstructionResolvesLiveEndpoints`.

UNTESTED: the nested-transaction branch of H3, and a real (not injected) restoration failure.
