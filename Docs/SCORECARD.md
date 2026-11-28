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

`--rule` applies `.graphformatter` rules on top of the project file for that run only
(`FGraphFormattingStyle::FScopedRuleOverride`), so one rule can be A/B tested on the same build.
A whole-project run (1,027 assets, 2,813 graphs) took 72 minutes with persisted sizes and 39 minutes
with detached sizes on the same machine (one run each, different builds; not a benchmark).

`--assets-file` (C++ `AssetsFile=`) reads one object path per line, so lists longer than a command
line work. Listed assets are filtered through the asset registry before loading: non-Blueprint
assets are counted in the manifest's `skipped_not_graph`, paths absent from the registry (deleted
at head, not synced) in `skipped_missing`; a `.umap` contributes its level script Blueprint.
Graphs with the same Blueprint and graph name get a `__2`, `__3` suffix instead of overwriting.

`render-all` writes one before|after PNG per graph plus `index.csv` and `index.html` (sorted by
readability change; click a row to show its image). 2,471 graphs took 16 seconds with 24 jobs.

Each graph JSON holds `before`, `after`, optional `candidate` (the full layout the gate judged,
present only when it rejected or trimmed it), the format result and diagnostics, a second-pass
result (idempotence), and the existing C++ benchmark metrics.

## Metrics

| Group | Metrics (direction) |
|---|---|
| Hard defects | `overlaps`, `buried_knots` (reroute centre inside a node), `wire_through_node` (lower) |
| Clutter | `crossings_exec_exec`, `crossings_exec_data`, `crossings_data_data` (lower), `crossing_angle_mean_deg` (higher) |
| Flow | `backward_exec`/`_distance`, `backward_data`/`_distance` (lower), `forward_wire_ratio`, `primary_exec_straight_ratio` (higher) |
| Length and bends | `wire_length_total`/`_p95`/`_max`, `long_wires`, `input_wire_excess`, `knots_total` (lower) |
| Spacing and grid | `tight_gaps`, `tight_gaps_vertical` (lower), `on_major_grid_ratio` (higher) |
| Composite | `crossing_penalty`, `readability_penalty` (lower; weights in [READABILITY_SCORE.md](READABILITY_SCORE.md)), `primary_exec_bent` (lower) |
| Compactness | `bbox_area`, `area_per_node`, `aspect_ratio`, `ink_density` (information only: a wider or taller layout is not worse) |
| Document rules | `first_root_x_offset` (lower), `roots_left_aligned_ratio` (higher) |
| Mental map | `moved_ratio`, `displacement_mean`/`_max` (lower), `orthogonal_order_preserved` (higher) |
| Stability | `second_pass_moved` (lower; zero is a fixed point) |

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
- `readability_penalty` prices long wires and inputs far from their reader since 2026-11-28
  (untuned weights, READABILITY_SCORE.md); it still does not measure layout area.
- Metrics measure the formatter's own aesthetic targets; they are not a user study.

## Pitfalls found while building it

- `-ExecCmds` splits on `,` only; a trailing `;Quit` arrives inside the arguments.
- Editor style (`Graph.Panel.GridRulePeriod`) is not ready on frame 0; the command waits 30 ticks.
- Config-backed `UFormatterSettings` read as zero headless; the command pins the corpus values.
- An unrooted settings object was collected while Blueprints loaded, producing a 16,777,088-unit
  cell size; all objects the loop reads are now held by `TStrongObjectPtr`.
