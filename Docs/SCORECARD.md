# Graph scorecard

A headless measurement suite that formats transient copies of every Blueprint graph and scores
the before, proposed and applied layouts with metrics computed independently of the
formatter's own safety gate. Source assets are never modified.

## Run it

```powershell
# from Labrador/Plugins/Development/GraphFormatter
python -I -B Tools/Scorecard/run_scorecard.py --out <dir> --paths /Game --rule SubsectionDataFlow=ShiftRight
python -I -B Tools/Scorecard/run_assets_file.py <assets.txt> --out <dir> --rule SubsectionDataFlow=Ignore
python -I -B Tools/Scorecard/run_scorecard.py --out <dir> --assets-file <assets.txt> --timeout 14400
python -B Tools/Scorecard/scorecard.py report  <dir>
python -B Tools/Scorecard/scorecard.py compare <dirA> <dirB> --md compare.md
python -B Tools/Scorecard/scorecard.py find    <dir> shifted --assets-out assets.txt
python -B Tools/Scorecard/scorecard.py render  <dirA> <graph> --other <dirB> [--left S] [--right S] --out x.png
python -B Tools/Scorecard/scorecard.py render-all <dir> [--out renders] [--jobs N]
python -m pytest Tools/Scorecard/tests
```

`--rule` applies `.graph-format` rules on top of the project file for that run only
(`FGraphFormattingStyle::FScopedRuleOverride`), so one rule can be A/B tested on the same build.
A whole-project run (1,027 assets, 2,813 graphs) took 72 minutes with persisted sizes and 39 minutes
with detached sizes on the same machine (one run each, different builds; not a benchmark).

`--assets-file` (C++ `AssetsFile=`) reads one object path per line, so lists longer than a command
line work. Listed assets are filtered through the asset registry before loading: non-Blueprint
assets are counted in the manifest's `skipped_not_graph`, paths absent from the registry (deleted
at head, not synced) in `skipped_missing`; a `.umap` contributes its level script Blueprint.
Graphs with the same Blueprint and graph name get a `__2`, `__3` suffix in run order (sorted object
path, then Blueprint graph order) instead of overwriting; the manifest lists them in `renamed_files`.
Each graph JSON's `graph_path` is the graph's full object path; `compare` and `render --other` join
runs on it and fall back to file names for runs that lack it. Until 2026-12-07 the transient copy of a
graph was found by name, so in runs without `--edit` the nine `ABP_Unarmed__Transition__2`..`__10`
records repeat one graph (checked in `run192_shared_on`); `--edit` runs dropped them because the shared
copy lost its second node (2,462 vs 2,471 graphs).

The manifest and every graph JSON carry `schema` 1 (`SchemaVersion` in `GraphFormatterScorecard.cpp`).
`run_scorecard.py` exits 0 only when all of these hold, 1 otherwise and 2 on timeout:

- the editor process exited with code 0;
- the log has the `Scorecard: wrote N graph(s)` summary and no scorecard error line;
- `manifest.json` was written by this run: it changed since launch and is not older than the start;
- the manifest is a JSON object whose `graphs` list holds N file names (N from the last summary line),
  reports no failed write (`write_failed`, `write_failed_files`), and every listed file exists.

A run that wrote 0 graphs with an empty `graphs` list passes and prints `EMPTY`. A `{}` manifest, or a
manifest that lists fewer files than the log reports, fails. All 656 manifests under
`Saved/Scorecard/touched_3mo` pass the manifest rules (checked 2026-12-12; past exit codes unknown).

`render-all` writes one before|after PNG per graph plus `index.csv` and `index.html` (sorted by
readability change; click a row to show its image). 2,471 graphs took 16 seconds with 24 jobs.

Renders for owner review (owner, 2026-12-08): every comparison shows the original graph (`before`)
and the current editor output (a run with no switches, `after`) first, then the variants.

Crossings ignore weaving (owner, 2026-12-08). Two drawn splines often meet 2-3 times without
changing order. Hits of one wire pair, in order along the first wire, form one group while the first
wire's path between them stays within `WEAVE_DISTANCE` (32 units, about one pin pitch: 78% of
neighbouring pins are 28-32 apart; the separation histogram has no natural gap) of the second wire.
A group of k hits counts k mod 2; a hit on a polyline vertex counts once. `crossings_total`, the
per-kind counts and the penalties use this count; `crossings_raw_total` keeps every hit and
`crossings_weave` the difference. Because metrics are recomputed from the JSON, older runs give the
new numbers too. run212 (OBSERVED): crossings 18,507 -> 13,264, penalty 13,076 -> 11,304; the
original graphs 7,273 -> 5,301. Tests: `tests/test_crossing_weave.py`. The formatter gate counts
raw hits unless `GraphFormatter.Experiment.CrossingWeaveDistance=32` (default 0), so
`crossing_tradeoff` mirrors the gate only with that switch on.

`crossing_tradeoff` is the gate's rule (`EvaluateCrossingTradeoff`, `K2ReadabilityScore.cpp`), pair
identities included. `measure()` returns `crossing_pairs`: the wire pairs with at least one counted
crossing, each wire named by its endpoints (source node, source pin, target node, target pin). Every
pair the original lacks costs `NEW_CROSSING_PAIR` (0.05) and makes the rule apply, so a crossing
replaced by another at an equal count is rejected unless something else improves. Without
`crossing_pairs` in both states, or an explicit `new_pairs`, it raises instead of assuming none.

Each graph JSON holds `before`, `after`, optional `candidate` (the full layout the gate judged,
present only when it rejected or trimmed it), the format result and diagnostics, a second-pass
result (idempotence), and the existing C++ benchmark metrics.

## Metrics

| Group | Metrics (direction) |
|---|---|
| Hard defects | `overlaps`, `buried_knots` (reroute centre inside a node), `wire_through_node` (lower) |
| Clutter | `crossings_exec_exec`, `crossings_exec_data`, `crossings_data_data` (lower), `crossing_angle_mean_deg` (higher) |
| Tangle (2026-12-07, information only, not in the penalty) | `crossings_same_source`: crossings between wires of one source pin, also in the totals above. `crossing_clusters`: groups of 2+ crossings chained within one cell. `crossing_tangle`: per group of c crossings, c(c-1)/2, so a lone crossing costs 0 and a criss-cross of several wires costs more than the same crossings spread out; same-source crossings are left out. Wires of one source pin through a common reroute (one lane net) are never compared. (lower) |
| Flow | `backward_exec`/`_distance`, `backward_data`/`_distance` (lower), `forward_wire_ratio`, `primary_exec_straight_ratio` (higher) |
| Length and bends | `wire_length_total`/`_p95`/`_max`, `long_wires`, `input_wire_excess`, `knots_total` (lower) |
| Spacing and grid | `tight_gaps`, `tight_gaps_vertical` (lower), `on_major_grid_ratio` (higher) |
| Composite | `crossing_penalty`, `readability_penalty` (lower; weights in [READABILITY_SCORE.md](READABILITY_SCORE.md)), `primary_exec_bent` (lower) |
| Compactness | `bbox_area`, `area_per_node`, `aspect_ratio`, `ink_density` (information only: a wider or taller layout is not worse) |
| Document rules | `first_root_x_offset` (lower), `roots_left_aligned_ratio` (higher) |
| Mental map | `moved_ratio`, `displacement_mean`/`_max` (lower), `orthogonal_order_preserved` (higher) |
| Stability | `second_pass_changes` (lower; zero is a fixed point): nodes and comments moved, resized, added or removed, reroute knots moved, added or removed, and wire routes added or removed between `after` and `second`. Routes are compared per endpoint pair (source node and pin, target node and pin) by knot count and ordered waypoints within 1 unit, so two wires that swap routes count 2 each; regenerated knot ids are never compared. Empty (not evaluated, never 0) when the record, `after`, `second` or the second press is missing or failed; `report` totals count those graphs as `second_pass_not_evaluated`, and a total with no evaluated graph is empty. A missing run directory stops `report`/`compare` |

`compare` reports per-metric better/worse/same counts instead of one weighted score, because any
weighting is a policy choice. Nodes are matched by object name: duplicating a Blueprint
regenerates node GUIDs.

## What it proves and what it does not

- Geometry defaults to `--geometry detached`: each node is measured from a panel-free widget at
  1:1, so sizes and pin offsets match what the editor draws (0 of 97 nodes wrong in the live
  probe). `--geometry persisted` reproduces older runs: saved size or the 160 x 80 fallback, which
  is wrong for 89% of nodes and overstated original overlaps 1,135 vs 298 true. Positions are the
  saved ones and wires use the formatter's Kismet spline model; results are not screenshots.
- PNGs from `render` are schematic drawings of that geometry. Input wires (stacked pure input to
  its reader) are drawn thin grey-blue and never flagged backward or through-node, as in the metrics.
  With `--other`, each panel is titled with its own run and file name and drawn with its own record's
  cell. A node title too wide for its box keeps its longest prefix that fits with `...`; a box too
  small for `...` shows no title.
- `readability_penalty` prices long wires and inputs far from their reader since 2026-11-28
  (untuned weights, READABILITY_SCORE.md); it still does not measure layout area.
- Metrics measure the formatter's own aesthetic targets; they are not a user study.

## Pitfalls found while building it

- `-ExecCmds` splits on `,` only; a trailing `;Quit` arrives inside the arguments.
- Editor style (`Graph.Panel.GridRulePeriod`) is not ready on frame 0; the command waits 30 ticks.
- Config-backed `UFormatterSettings` read as zero headless; the command pinned the corpus values.
  Since 2026-12-09 every value comes from `.graph-format`; `Mode=preserve` and `RoutingBudget=`
  are rule overrides applied before `Rules=`.
- An unrooted settings object was collected while Blueprints loaded, producing a 16,777,088-unit
  cell size; all objects the loop reads are now held by `TStrongObjectPtr`.
