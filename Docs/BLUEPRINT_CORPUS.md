# Authored Blueprint regression corpus

The Graph Formatter integration corpus protects real, hand-arranged project graphs instead of relying only on synthetic graph motifs. It duplicates each complete Blueprint under `/Engine/Transient` before formatting, preserving Unreal's event-node ownership invariants while ensuring an automation run cannot move nodes, add reroutes, dirty, save, or otherwise mutate a source asset.

The focused test filter is:

```text
Project.Unit Tests.GraphFormatter.K2Corpus.BlueprintModes
```

Use the Labrador `test` task with that filter. Every manifest asset is exercised in both
**Preserve Human Layout** and the checked-in **Canonical Reflow** policy, with a separate
format-and-route duplicate for each mode. Build and test through Labrador so Unreal automation
failures are read from the generated report rather than inferred from the editor process exit code.

## Current corpus

The manifest is checked into `Private/Tests/K2BlueprintCorpusTests.cpp`. The July 28, 2026 refresh used local Blueprint-open history, currently opened Perforce files and their revision signal, asset modification time, and fresh adjacent `.T3D` exports for newly admitted assets. It retired three deleted Organic prototypes and separately admitted `BP_LoomLiftCatWalk`, the only substantial current Loom Blueprint outside the corpus. This one asset does not claim equivalent coverage for all three deleted prototypes. On July 29, all 14 manifest entries were re-audited for twin freshness; the stale `BP_DrinkMeStation` and `BP_WorldItem` folders were re-exported, leaving every corpus `.T3D` at least as new as its `.uasset`. The resulting corpus is deterministic in CI; it does not change according to the current machine's recent-files list.

| Blueprint | Why it is included |
|---|---|
| `BP_LoomLift` | Most recently opened large Loom Blueprint; broad event/function coverage. |
| `BP_LoomLiftCatWalk` | Recently saved large top-level Loom Blueprint: 135 K2 nodes across 15 graphs. |
| `BP_LoomModuleItem` | Recently opened and most recently saved core Loom item. |
| `BP_LoomMod_DroneClamp` | Highest local Blueprint-open count in the available editing sessions. |
| `BP_LoomMod_LightCable` | Recently opened and saved module graph. |
| `BP_LoomCradle` | Root of the currently edited Loom feature. |
| `BP_LoomCradleHex` | Current simple-function grid-alignment and inherited/read-only graph repro. |
| `BP_LoomSlotDriver` | Recently saved/currently edited LLM-generated feature driver: 238 K2 nodes across 10 graphs. |
| `BP_DrinkMeStation` | High-revision, large, carefully hand-formatted production graph. |
| `BP_DrinkMeIngredientSlot` | Recently opened DrinkMe slot graph. |
| `BP_DrinkMeOutputSlot` | Frequently revised sibling slot graph. |
| `BP_WorldItemSlot` | Recently opened large item-slot graph. |
| `BP_WorldItem` | Frequently revised foundational item graph. |
| `BPC_ResourceCarrier` | Current `DropHeldActor` and `DetachActor` no-op/spacing regressions, including an authored multi-link data bus beneath the execution spine. |

Intermediate compiler graphs and `_MERGED` artifacts are excluded. Every eligible authored event, function, macro, and collapsed K2 graph with at least two nodes is exercised.

The LoomCradle slice intentionally includes every graph-bearing top-level Blueprint. Its module children currently contain near-identical six-node shells, so `BP_LoomMod_DroneClamp` and `BP_LoomMod_LightCable` provide representative module coverage without multiplying structurally duplicate cases. Promote another module independently if its authored graph diverges.

## Acceptance gates

Each graph is duplicated into `/Engine/Transient` for each mode. Both use a 128-unit
visible major-grid cell, hybrid snapping, 160-unit execution spacing, 96-unit
node/branch spacing, and 256-unit base component spacing. Canonical runs load the
checked-in `.graph-format` policy, which promotes the subsection gutter to four
major cells.

Geometry is `FGraphGeometrySnapshot::CaptureDetached`: every node is measured from a panel-free widget at
1:1, recaptured before each pass. Before 2026-11-27 the corpus used saved sizes or 160x80, which were wrong
for 89% of nodes ([READABILITY_SCORE.md](READABILITY_SCORE.md)).

For **Format Graph**, the corpus requires:

- identical node count and exact physical pin-link topology;
- no increase in node overlaps, sub-cell horizontal semantic-node gaps, backward execution edges, or preferred execution bends, and no material regression in backward data flow;
- any added or swapped crossing paid for by other readability gains ([soft crossings](READABILITY_SCORE.md));
- no increase in wires passing beneath unrelated nodes;
- no newly introduced sub-cell gap on a directly connected, straight primary execution edge (an unchanged authored short gap is preserved rather than misreported as formatter damage);
- in Preserve mode, execution-root horizontal and vertical drift limited to half a coarse cell, with root reading order unchanged;
- in Preserve mode, graphs with no measured readability improvement to keep at least 65% of nodes within one coarse cell of their authored position; an improving candidate may move at most 65% beyond a cell, with a three-node allowance so a small exec/data chain can be straightened without forcing Canonical Reflow;
- a second pass to move zero nodes, resize zero comments, and preserve topology.

The `EventGraph` in `BP_LoomCradle` and `BP_LoomSlotDriver` must produce a genuinely formatted result with useful node movement. These deliberately messy LLM-generated graphs are cleanup targets, so a readability-gate no-op is a failure rather than an acceptable "safe" result.

`BPC_ResourceCarrier.DropHeldActor` and `BPC_ResourceCarrier.DetachActor` have the same useful-movement requirement. `DetachActor` must leave at least one complete visible major-grid cell between consecutive straight execution nodes. Its authored data-bus reroutes must also retain their horizontal channel while aligning the receiver-side reroute to the receiving input-pin column and each source/intermediate reroute to the corresponding output-pin column, measured at the real pin anchor, unless the formatter reports it kept the column because aligning would put a wire under a node or create an overlap.

For **Format + Route Wires**, every knot is collapsed while topology is compared (since 2026-12-07, because `CleanUpReroutes` may replace author data reroutes). The real endpoint topology must remain identical, and every authored node must remain except the author reroutes the result reports as removed; overlaps, sub-cell horizontal semantic-node gaps, and wire-under-node counts cannot increase; crossings must be paid for; backward data flow cannot materially regress; and a second pass may not move nodes, create more knots, or grow the graph.

The harness fingerprints every source graph's authored node positions, dimensions, and pin links before testing and verifies that state plus the source package dirty flag afterward.

The automation geometry is intentionally deterministic and headless: persisted node dimensions are used when available, with the same adapter fallback sizes and ordered pin offsets used by the formatter. Wire-under-node regressions are checked both by the normalized adapter model and by an independent physical-graph oracle that traverses actual pin links and formatter-owned reroute chains, uses stable wire/node-pair identities, and evaluates the rendered-spline approximation. The oracle fails closed if a real link or pin anchor cannot be measured or its deterministic work budget is exhausted. This covers asset loading, the K2 adapter, physical link traversal, layout, routing, topology, stability, and source immutability. Screenshot/Slate-geometry goldens remain a complementary visual test because a headless metric cannot fully decide whether a graph "looks human."

## Refreshing the corpus

1. Use `p4-list-opened` to identify Blueprints currently being worked on.
2. Review recent `LogAssetEditorSubsystem: Opening Asset editor for Blueprint` entries in the local Labrador editor logs. Count repeated opens and retain the latest occurrence.
3. Prefer assets that add new graph motifs or materially more complex hand-authored layout; do not add a dozen near-identical child Blueprints just because they share one changelist.
4. Confirm the adjacent `.T3D` exists and is at least as new as the `.uasset`. If not, run `export-asset-text` on the narrowest practical `/Game` folder and review the export before admission.
5. Add a stable object path, descriptive test label, and selection evidence to `BlueprintCorpus`.
6. Build the editor, run the corpus filter, and inspect every before/after metric line. A threshold should only be changed when the human-readable rule changed-not merely to bless a new regression.
7. Keep visual before/after captures for any graph whose accepted output moves substantially. Promote a representative capture to a geometry/screenshot golden when it exposes a failure that the numeric gates cannot distinguish.

Assets may leave the corpus when they are deleted or superseded, but an unloadable path is a test failure rather than an automatic skip. That makes renames and accidental coverage loss visible.
