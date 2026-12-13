# Readability score, soft crossings and measured node sizes

Status 2026-11-28. Every number below names the run it comes from.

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

The overlap term counts only *visible* overlaps: two semantic nodes, or a reroute whose drawn
centre is inside a node. A 42x24 reroute box grazing a node edge is still a hard "no new overlap"
defect, but freeing it does not pay for crossings. Before this rule, `BPC_CommandQueue.EnqueueCommand`
traded 6 real crossings for 3 such grazes.

The cost of added crossings is multiplied by `1 + 0.25 x added`, so six crossings cost
more than six single ones. A candidate is accepted when the net change is below zero, so a layout
identical except for one crossing loses to the one without it.

Layout area is not a term: a wider or taller layout is not worse. The weights are **untuned
(PROPOSED)**; they were chosen so one forward data wire pays for about two data-over-exec
crossings, not fitted to user judgement.

The router follows the same rule. A clear direct wire keeps the no-crossing alternative, so
routes that add crossings to it are refused. A wire hidden under a node takes the route with the
fewest added crossings, because a visible crossing reads better than a hidden wire.

**Penalty-only terms** (added 2026-11-28, untuned, PROPOSED). They rank layouts in
`ComputeReadabilityPenalty` and the scorecard's `readability_penalty`, but are not crossing
trade-off terms, so a wider canonical layout never has to buy its length with fewer crossings:

| Term | Weight |
|---|---|
| long wire (rendered length over 12 cells) | 1.0 each |
| input wire excess: pin distance from a stacked input to its reader beyond 4 cells | 0.25 per cell |

The scorecard mirrors the weights in `scorecard_metrics.WEIGHTS` and reports `crossing_penalty`
and `readability_penalty`. Both sides are tested on the same cases
(`K2ReadabilityScore.Spec.cpp`, `tests/test_metrics.py::TestReadabilityPenalty`).

## Evidence: soft crossings

The run covered 56 assets whose subsection shift fires (324 graphs), with `SubsectionDataFlow=ShiftRight`. Each graph is scored against its own original with the scorecard's independent metrics:

| Run | Better | Worse | Penalty total | Graphs adding crossings |
|---|---|---|---|---|
| no shift (`shifted_noshift`) | 291 | 3 | 23,227 -> 17,682 | 13, all paid for |
| shift, hard crossings (`shifted_shift`) | 292 | 0 | -> 17,503 | 13, all paid for |
| shift, soft crossings (`shifted_soft`) | 297 | 0 | -> 16,130 | 66, all paid for |
| same, true node sizes (`shifted_soft_detached`) | 296 | 0 | 15,690 -> 9,438 | 93, all paid for |

Soft against hard, both shifted, as totals:

- overlaps 1,012 -> 915
- wires under nodes 599 -> 546
- backward data 1,604 -> 1,513
- bent primary exec 804 -> 732
- crossings 2,943 -> 2,985 (+1.4%)
- knots 64 -> 144
- long wires 100 -> 134

Mental-map stability is lower: `orthogonal_order_preserved` is worse in 74 graphs.

The real-world case is `BPC_ResourceCarrier.WidgetHandling`. The hard gate rejected the shifted
layout because the widget value from `AddHUDWidget` crosses the lower subsection's exec wire on
its way to `CloseWidget`. Soft crossings accept it: penalty 54.7 -> 0.5, with no backward data,
overlaps, wires under nodes or bends, and one data-over-exec crossing. See
`scorecard/widgethandling_hard_vs_soft_crossings.png`.

What this does not prove: the weights match human judgement. Only a blinded comparison can show
that.

## Node sizes were wrong (UE 5.7, fixed)

The live probe is `K2NodeSizeAccuracyTests.cpp`. Its ground truth is each node's panel widget geometry at 1:1 zoom, with the node fully in view:

| Graph | Zoom-to-fit | Old capture wrong (>8 units) | Max error | Fallback wrong |
|---|---|---|---|---|
| `BP_LoomLiftCatWalk.EventGraph` | 0.25, LOD 1 | 18 / 29 | 129 x 30 | 25 / 29 |
| `BPC_ResourceCarrier.EventGraph` | 0.20, LOD 0 | 62 / 68 | 206 x 21 | 68 / 68 |

The old capture labelled every one of those sizes "Slate geometry".

The cause is in the engine (`SGraphPin.cpp:1503`, `SGraphNode.cpp:1697`). Below full detail, pin names switch to low-detail and add-pin buttons collapse, so a zoomed-out node measures narrower than it draws. Culled nodes also keep stale tick geometry.

The fix is `EGraphNodeSizeSource::DetachedWidget`. Each node is measured from a panel-free widget prepassed at scale 1, which reports `DefaultDetail`, and its pins are arranged inside that widget. After the fix (TESTED-PASS), 0 of 97 nodes are wrong at zoom-to-fit, with max error 0 x 0.

Effect on `BPC_ResourceCarrier.EventGraph`, sub-cell gaps measured with true sizes (31 before formatting):

| Sizes used to format | Gaps after formatting |
|---|---|
| zoom-to-fit, before the fix | 14 |
| headless fallback | 17 |
| fixed capture | 1 |

Overlaps were 0 in every mode. `K2.LiveSlate.LoomLiftCatWalkEventGraph`, failing before this work, now reaches its fixed point.

Effect on the scorecard: 89% of nodes (6,150 / 6,885) have fallback sizes off by more than 8 units. Measured with true sizes, the original graphs have 298 overlaps, not 1,135. Formatting with true sizes leaves 225 overlaps and 950 sub-cell gaps; formatting with fallback sizes leaves 349 and 1,661. The scorecard now defaults to `Geometry=detached`. Runs from before this change used fallback sizes, so their overlap and wire-under-node numbers are approximations.

Reroute knots keep no captured pin offsets. The engine overlays both knot pins at the centre
(`SGraphNodeKnot::UpdateGraphNode`), and so does the formatter's wire model. Edge anchors
misplaced every aligned reroute by half a knot (21 units); found by the corpus re-baseline.

Still open: a detached widget shows every pin, so when the panel hides unconnected pins it
measures larger than drawn. That errs on the safe side.

## Touched and recently changed graphs (`touched_3mo`, 2026-11-28)

Asset list: every `.uasset`/`.umap` in a submitted change by `sharad`, opened now, or changed in
`//Labrador/main/Labrador/...` since 2026-08-28; 2,146 listed, 1,115 not graphs, 45 deleted at head,
986 graph assets, 2,471 graphs. Build with Rule 6 (inputs stacked below the consumer), detached
sizes, `ShiftRight`. 45 minutes. Not comparable with `game_detached_final`: different assets and build.

Status: 2,390 formatted, 63 LayoutFailed (all comment capture/overlap guards, no change), 18 no
changes. Second pass moved 0 nodes in every graph. 6 safety-rejected.

| Metric | Before | After |
|---|---|---|
| overlaps | 1,751 | 914 (-48%) |
| wires under nodes | 1,238 | 865 (-30%) |
| crossings, all wires | 7,273 | 8,177 (+12%) |
| crossings, input wires excluded | 2,610 | 2,465 (-6%) |
| backward exec / data | 201 / 262 | 134 / 134 |
| bent primary exec | 1,780 | 1,222 (-31%) |
| sub-cell gaps | 9,932 | 2,168 (-78%) |
| readability penalty | 46,520 | 21,604 (-54%); 2,016 graphs better, 11 worse |
| long wires | 163 | 609 (+274%) |
| area (information) | | +97% |

Defects found in the images (VERIFIED from the dumps, causes INFERRED):

- 729 graphs (30%) had the primary layout rejected (519 for a new wire-under-node pair) and took
  the metric-gated fallback. In 39 of the 41 graphs that gain an input more than 2,048 units from
  its reader, the fallback moved the input to its candidate position and left the reader near its
  authored one (`BP_EvaSuit.EventGraph`: 15,600 apart).
- `Test_PauseMenu` and `TEST_LabUIService` EventGraphs: the candidate is under 5,200 wide; the
  fallback accepted 492 and 606 steps and widened them to 181,154 and 216,610.
- The readability penalty rates all of these better. It does not price long wires or separation.
- With the primary layout accepted (1,722 graphs), non-input crossings rose 331 -> 547.

### Fixes and rerun (`touched_3mo/run3`, same assets, 47 minutes)

Causes VERIFIED in `BuildConservativeFallback`:

- Runaway width: `TryRightSideColumnShift` moved every connected node at or right of the target's
  column. In an execution cycle that includes the node the gap is measured from, so the gap never
  opened, no metric changed, and each pass repeated the shift. The shift now refuses to move its
  anchor.
- Stranded inputs: input wires are exempt from backward and wire-under-node, so moving an input
  alone cost nothing. The fallback now moves each stacked-input tree with its reader, at the
  primary layout's offsets (Canonical only).
- Every fallback step must also keep each input wire within the longer of its authored length and
  its primary length + 2 cells, keep the layout within the larger of its authored extent and its
  primary extent + 8 cells, and not trip the comment capture/overlap guard. The guard used to judge
  only the final layout and then refused the whole format. Slack is on the primary side only: on
  the authored side it grew by one slack per format and broke idempotence (5 corpus cases).

| Metric (2,471 graphs) | Before | run (old) | run3 (fixed) |
|---|---|---|---|
| overlaps | 1,751 | 914 | 371 |
| wires under nodes | 1,238 | 865 | 718 |
| crossings | 7,273 | 8,177 | 8,341 |
| backward exec / data | 201 / 262 | 134 / 134 | 140 / 116 |
| sub-cell gaps | 9,932 | 2,168 | 1,216 |
| long wires | 163 | 609 | 394 |
| input wire excess (units) | 185,312 | 1,109,679 | 293,346 |
| readability penalty (new terms) | 47,045 | 24,380 | 15,487 |
| widest graph | | 216,610 | 11,578 |
| LayoutFailed | | 63 | 31 |
| inputs newly > 2,048 from reader | | 41 graphs | 5 graphs (2 also in the primary layout) |

Second pass moved 0 nodes in every graph in both runs. Graph by graph, 112 graphs score worse
than in `run` and 382 better. Regression tests: `K2Corpus.FallbackShape` (`Test_PauseMenu`,
`BP_EvaSuit`).

## Whole project with true sizes (`game_detached_final`)

1,027 assets, 2,802 scored graphs, `ShiftRight`, each graph against its own original:
2,434 better, **0 worse**, 368 unchanged; 513 graphs add crossings, all paid for.

| Metric | Before | After |
|---|---|---|
| overlaps | 1,997 | 1,324 (-34%) |
| wires under nodes | 2,456 | 1,613 (-34%) |
| crossings | 7,228 | 6,947 (-4%) |
| backward exec / data | 196 / 9,429 | 130 / 6,305 (-34% / -33%) |
| bent primary exec | 1,953 | 1,339 (-31%) |
| sub-cell gaps | 14,809 | 3,098 (-79%) |
| readability penalty | 79,771 | 40,476 (-49%) |
| long wires | 149 | 764 (+413%) |
| area (information) | | +85% |

Open: 5 graphs safety-rejected; `BPC_ShelfDecoratorCarrier.CreateRotatorForBlock` moves 2 nodes on
a second pass; long wires grew 5x, the main cost of a wider layout.

## Corpus re-baseline (true sizes)

The corpus formats and measures with `CaptureDetached`. 171 of 175 tests pass. The fallback-size
grid-X failures ("96"/"112") and the Preserve `AttachHeldItemToSocket` two-press case pass. Remaining:

- ResourceCarrier Canonical and Preserve: routed `DetachActor` leaves a 78-unit gap between
  `CallFunction_43` (290 wide, previously assumed 160) and `CallFunction_0`; closing it is
  refused by the hard backward-exec step rule (16 -> 64). Real defect, hidden before.
- Preserve `DrinkMeStation.BindBrewButtonEvent`: the movement budget (1,536) stops press one, a
  second press finishes. Preserve policy question.
- `PlannedPinReconstruction`: failing before this work.

Two DetachActor reroutes no longer align, because with true sizes aligning them puts a wire under a
node. The test now accepts *aligned, or kept with a reported hard-defect reason*.
