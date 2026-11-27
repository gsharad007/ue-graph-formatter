# Readability score, soft crossings and measured node sizes

Status 2026-11-27. Every number below names the run it comes from.

## Policy

**Hard defects** are still rejected outright when a candidate adds one: node overlap, wire under
an unrelated node, backward or bent preferred execution, sub-cell gap.

**Crossings are a soft cost.** A candidate may add or swap crossings only when its other
readability gains pay for them (`EvaluateCrossingTradeoff`, `Private/K2/K2ReadabilityScore.h`):

| Term | Weight |
|---|---|
| exec over exec crossing | 1.0 |
| data over exec crossing | 0.5 |
| data over data crossing | 0.25 |
| crossing swapped for another at equal count | 0.05 |
| overlap removed | 8 |
| wire under node removed | 4 |
| backward exec edge removed | 4 |
| bent preferred exec removed / sub-cell gap removed | 2 |
| backward data edge removed | 1.5 |
| backward data distance | 0.25 per cell |

The cost of added crossings is multiplied by `1 + 0.25 × added`, so six crossings cost
more than six single ones. A candidate is accepted when the net change is below zero, so a layout
identical except for one crossing loses to the one without it.

Layout area is not a term: a wider or taller layout is not worse. The weights are **untuned
(PROPOSED)**; they were chosen so one forward data wire pays for about two data-over-exec
crossings, not fitted to user judgement.

The router follows the same rule. A clear direct wire keeps the no-crossing alternative, so
routes that add crossings to it are refused. A wire hidden under a node takes the route with the
fewest added crossings, because a visible crossing reads better than a hidden wire.

The scorecard mirrors the weights in `scorecard_metrics.WEIGHTS` and reports `crossing_penalty`
and `readability_penalty`. Both sides are tested on the same cases
(`K2ReadabilityScore.Spec.cpp`, `tests/test_metrics.py::TestReadabilityPenalty`).

## Evidence: soft crossings

The run covered 56 assets whose subsection shift fires (324 graphs), with `SubsectionDataFlow=ShiftRight`. Each graph is scored against its own original with the scorecard's independent metrics:

| Run | Better | Worse | Penalty total | Graphs adding crossings |
|---|---|---|---|---|
| no shift (`shifted_noshift`) | 291 | 3 | 23,227 → 17,682 | 13, all paid for |
| shift, hard crossings (`shifted_shift`) | 292 | 0 | → 17,503 | 13, all paid for |
| shift, soft crossings (`shifted_soft`) | 297 | 0 | → 16,130 | 66, all paid for |
| same, true node sizes (`shifted_soft_detached`) | 296 | 0 | 15,690 → 9,438 | 93, all paid for |

Soft against hard, both shifted, as totals:

- overlaps 1,012 → 915
- wires under nodes 599 → 546
- backward data 1,604 → 1,513
- bent primary exec 804 → 732
- crossings 2,943 → 2,985 (+1.4%)
- knots 64 → 144
- long wires 100 → 134

Mental-map stability is lower: `orthogonal_order_preserved` is worse in 74 graphs.

The real-world case is `BPC_ResourceCarrier.WidgetHandling`. The hard gate rejected the shifted
layout because the widget value from `AddHUDWidget` crosses the lower subsection's exec wire on
its way to `CloseWidget`. Soft crossings accept it: penalty 54.7 → 0.5, with no backward data,
overlaps, wires under nodes or bends, and one data-over-exec crossing. See
`scorecard/widgethandling_hard_vs_soft_crossings.png`.

What this does not prove: the weights match human judgement. Only a blinded comparison can show
that.

## Node sizes were wrong (UE 5.7, fixed)

The live probe is `K2NodeSizeAccuracyTests.cpp`. Its ground truth is each node's panel widget geometry at 1:1 zoom, with the node fully in view:

| Graph | Zoom-to-fit | Old capture wrong (>8 units) | Max error | Fallback wrong |
|---|---|---|---|---|
| `BP_LoomLiftCatWalk.EventGraph` | 0.25, LOD 1 | 18 / 29 | 129 × 30 | 25 / 29 |
| `BPC_ResourceCarrier.EventGraph` | 0.20, LOD 0 | 62 / 68 | 206 × 21 | 68 / 68 |

The old capture labelled every one of those sizes "Slate geometry".

The cause is in the engine (`SGraphPin.cpp:1503`, `SGraphNode.cpp:1697`). Below full detail, pin names switch to low-detail and add-pin buttons collapse, so a zoomed-out node measures narrower than it draws. Culled nodes also keep stale tick geometry.

The fix is `EGraphNodeSizeSource::DetachedWidget`. Each node is measured from a panel-free widget prepassed at scale 1, which reports `DefaultDetail`, and its pins are arranged inside that widget. After the fix (TESTED-PASS), 0 of 97 nodes are wrong at zoom-to-fit, with max error 0 × 0.

Effect on `BPC_ResourceCarrier.EventGraph`, sub-cell gaps measured with true sizes (31 before formatting):

| Sizes used to format | Gaps after formatting |
|---|---|
| zoom-to-fit, before the fix | 14 |
| headless fallback | 17 |
| fixed capture | 1 |

Overlaps were 0 in every mode. `K2.LiveSlate.LoomLiftCatWalkEventGraph`, failing before this work, now reaches its fixed point.

Effect on the scorecard: 89% of nodes (6,150 / 6,885) have fallback sizes off by more than 8 units. Measured with true sizes, the original graphs have 298 overlaps, not 1,135. Formatting with true sizes leaves 225 overlaps and 950 sub-cell gaps; formatting with fallback sizes leaves 349 and 1,661. The scorecard now defaults to `Geometry=detached`. Runs from before this change used fallback sizes, so their overlap and wire-under-node numbers are approximations.

Still open:

- The headless corpus tests still use fallback sizes.
- A detached widget shows every pin, so when the panel hides unconnected pins it measures larger than drawn. That errs on the safe side.
