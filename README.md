# Graph Formatter for Unreal Engine

Graph Formatter arranges Unreal Engine graphs automatically. Blueprint/K2 graphs use a deterministic, execution-first formatter designed for human-readable flow; other supported graph editors use the repaired generic layered formatter.

The plugin remains based on Howaajin's MIT-licensed [Graph Formatter](https://github.com/howaajin/graphformatter).

For the project-owned formatting rules, read [Canonical Reflow contract](Docs/CANONICAL_REFLOW.md).
For the regression diagnosis, dependency/license evaluation, native architecture, routing model, validation plan, limitations, and roadmap, read [Ultimate Blueprint Graph Formatter](Docs/ULTIMATE_FORMATTER.md).

## Usage

Select exactly the nodes you want to arrange, or deselect everything to format the whole graph.

The toolbar shows icons only; hover an icon for its name. Blueprint editors show Format, its
options arrow, Tidy, its options arrow and Flat Spline. The Format arrow also holds Compare. Other
graph editors show only Format, because Tidy, the reroute options, Compare and Flat Spline need a
Blueprint graph. An options arrow is disabled whenever the button next to it is disabled.

- **Format Graph** lays out the graph (or the selection) with the folder's `.graph-format` rules. It moves nodes and resizes selected comments without changing what is connected. Whether it also adds reroute nodes is decided by `RouteWiresOnFormat` in the file. It is unbound by default so it does not replace stock Blueprint **Find** (`Ctrl+F`); assign a chord under **Editor Preferences > Keyboard Shortcuts** if desired.
- **Tidy Graph** formats with `LayoutMode = PreserveHumanLayout` for that press: each event group stays where you put it, and overlaps and wires are repaired. Every other rule still comes from the file.
- The arrow next to Format and next to Tidy holds the reroute choices for that button: **+ Route Wires** adds standard `UK2Node_Knot` reroute nodes to crossing, obstructed, backward, or unusually long wires; **Without New Reroutes** adds none, even when the file sets `RouteWiresOnFormat`. **+ Local Variables** is shown disabled: it is not implemented.
- **Place Block** (`Shift+E`) keeps the existing block-placement workflow.
- **Flat Spline Rendering** draws Blueprint wires the other way from the folder's `WireDrawing` rule (see Settings) for this editor session only. Nothing is saved: the next editor session follows the file again, and Unreal's Graph Editor wire curve settings are never changed. The button is checked when the graph you are working in draws straight wires. It is not a layout or routing command.

Every formatting value comes from `.graph-format` files; there are no per-user settings, no
settings page and no console overrides of file keys. Lookup works like `.clang-format`: the
nearest `.graph-format` between the asset's folder and the project directory decides. A file
with `InheritParentConfig = true` is applied on top of the next file up; a file without it
replaces every file above it. `DisableFormat = true` turns formatting off for a folder and its
subfolders. `GraphFormatter.ShowSettings [/Game/Folder]` prints every key with its value, the
file and line that set it, its default and one line of help.

The checked-in `Labrador/.graph-format` lists every key. It selects Canonical Reflow, one-cell
data node gaps, event groups on a four-cell grid, a stable-result check, and sets
`RouteWiresOnFormat = true` and `ReplaceAuthoredReroutes = true`, so **Format Graph** routes
wires and replaces author data reroutes too. Only `GraphFormatter.Experiment.*` console
switches (trial code, off by default) change layout outside the files.

## Blueprint/K2 layout

The K2 formatter separates execution flow from data dependencies instead of treating every pin equally:

- **Canonical Reflow** is the checked-in project default. It anchors the first execution root at its nearest authored major-grid position, aligns every later subsection root to that X column, and stacks complete subsection bounds top-to-bottom with a four-cell gutter. **Preserve Human Layout** (`LayoutMode = PreserveHumanLayout` in a folder's `.graph-format`) retains authored event-island anchors and rejects broad movement without a concrete readability gain.
- Event-rooted execution islands are discovered from execution wiring only. Delegate and data links may cross between islands without flattening them into one layout paragraph.
- Execution strongly determines left-to-right ranks.
- The primary execution path is pin-aligned so wires stay visually straight where integer node positions permit it.
- Execution-pin alignment has priority over node-top Y snapping. Columns, event anchors, and provider satellites use the visible major Blueprint canvas grid (128 graph units with Unreal's default 16-unit snap and 8-cell rule period).
- Every execution column begins after the widest node or pure-input compound in the previous column, with at least one complete layout cell of empty horizontal space. Preserve mode expands cramped authored gaps but propagates that expansion forward instead of compacting any later generous rank-to-rank gap.
- Branch output order is a hard ordering constraint; alternating median/barycenter sweeps and adjacent swaps reduce crossings around it.
- Long execution edges use virtual layout vertices, avoiding rank compression and arbitrary layer wrapping.
- Cycles are condensed deterministically and laid out with a stable fallback.
- Pure data providers are placed in consumer-local, pin-ordered columns. Their authored above/below side is stable, collision stacks grow outward from the consumer, and the widest provider defines the shared column. Impure upstream sources constrain pure chains to remain forward-running.
- Event islands are stacked in authored top-to-bottom order and are never shelf-packed horizontally. Canonical Reflow preserves the first authored root's snapped anchor; later execution roots share its X column. Preserve mode uses the authored median X. Loose data-only islands are packed after execution subsections so they cannot displace the document's first execution root.
- Hybrid grid snapping snaps columns and alignment blocks while preserving execution-pin alignment.
- Fixed, unselected nodes are obstacles. Formatted components move clear of them rather than overlapping them.
- Selected comments include their contents recursively. Selected and nested comments are resized inside-out without dropping stationary contents. In a partial selection an unselected comment keeps its rectangle; a selected node that ends outside it is reported as C1.

The formatter captures public Slate geometry after a normal editor tick. Persisted positions and trustworthy desired or persisted sizes can support off-screen nodes, while pin anchors can use deterministic ordered offsets when live pin geometry is unavailable. If any node still has no measurable or persisted size, the formatter requests one normal panel update, retries once, and then aborts before mutation. It never invents a generic node rectangle, alters zoom, ticks widgets manually, or accesses private Slate members.

## Wire routing

Routing (**+ Route Wires**, or Format when the file sets `RouteWiresOnFormat = true`) uses deterministic rectilinear logical channels and only materializes a route after every waypoint is known to be safe under an approximation of Unreal's rendered Kismet spline. The complete graph-wide wire field-including stationary wires outside a partial selection-reserves its rendered curves, and accepted routes additionally reserve their knot boxes. Candidate knot rectangles may not overlap semantic nodes, other knots on the same route, or reserved generated knots. A candidate may intersect only wire identities that its current baseline already intersects, so sequential rerouting can preserve or remove crossing pairs but cannot introduce a new pair after the layout safety gate. Long execution edges can reuse the layout core's virtual-rank waypoints. Each wire is replaced transactionally; if Unreal's K2 schema rejects any part of a knot chain, the chain is removed and the original direct connection is restored and verified.

Generated knots are tagged as Graph Formatter routes. Later layout passes validate and collapse those chains back to their real logical endpoints and exclude the generated presentation nodes from ranking. The engine-independent core has repeated-build coverage, and repeated routing does not extend a validated generated chain. Knot creation and pin rewiring bypass Unreal's nested user-action transactions and per-link Blueprint dirtying; the entire operation is one undo step and the Blueprint is marked once. Direct-wire crossings are routing triggers: execution wires keep priority over data wires, and equal-priority wires yield in stable order. Reverse-facing manual-knot endpoints retain their rendered side; multi-link manual-knot junctions stay authored when replacing one neighbor could change Unreal's average-based tangent direction. Routing remains best effort-a wire stays unchanged when no safe candidate fits the knot cap or when the deterministic planning budget is exhausted. This is not a global minimum-crossing solver.

## Settings

`Labrador/.graph-format` lists every key with a comment; [Canonical Reflow contract](Docs/CANONICAL_REFLOW.md#project-style)
names them, and `GraphFormatter.ShowSettings` prints one line of help for each. The Blueprint
layout spacings are cell-based: `CellSize` (128, rounded up to a visible major grid square),
`ColumnGap` (160), `DataNodeGapCells`, `EventGroupGridCells` and `BranchPathGapCells`. The
generic layout for other graph editors uses the `Generic*` keys.

`WireDrawing` sets how wires are drawn: `Editor` (Unreal's curves, set in `Labrador/.graph-format`)
or `Straight`. It applies only to graphs whose schema is exactly `UEdGraphSchema_K2` (event graphs,
functions and macros); Animation graphs, state machines and other graph types keep their own drawing.
The value is read once per asset and kept until the next Format or Tidy press, Flat Spline press, or
asset editor opening, so an edited file shows after one of those.

## Safety and determinism

- Without routing, formatting never creates or removes nodes or connections. **Without New Reroutes** always formats this way.
- Routing runs only when the press asks for it (**+ Route Wires**) or the file does (`RouteWiresOnFormat = true`, as in `Labrador/.graph-format`). It adds reroute nodes; with `ReplaceAuthoredReroutes = true` in Canonical Reflow it first replaces author data reroute nets by direct links. Logical connections stay the same.
- Node/comment changes and routing inputs are calculated before opening the outer transaction. The router then fully plans each wire before mutating that wire under the same transaction.
- A no-op cancels the outer transaction, creates no undo entry, and restores the package's prior dirty state.
- Node moves, comment bounds, and generated knots share one transaction.
- Selection and graph view are preserved.
- Stable node, pin, and edge identifiers-not pointer or container order-break layout ties.
- Before mutation, the adapter compares authored and proposed readability across all graph nodes and wires. It uses the same flattened Kismet spline geometry as routing, including reverse-facing user reroute tangents, and rejects candidates that introduce overlaps (including moved generated knots), sub-cell horizontal node gaps, backward execution, a bend or sub-cell gap in a preferred straight execution link (including links crossing a partial-selection boundary), materially worse backward data wiring, new wire-under-node paths, or a higher total execution/data crossing multiplicity. A second, deliberately independent physical-graph oracle traverses the actual pin-link graph through formatter-owned reroute chains and rejects any new stable wire/node intersection pair; it checks the primary layout, a conservative fallback before acceptance, and planned route waypoints before materialization. Either oracle failing to measure the complete graph or exhausting its deterministic budget fails closed. Equal-count crossing substitutions are permitted during placement so one changed pair cannot veto an otherwise better graph; installed reroutes retain the stricter per-wire crossing-identity monotonic gate. Preserve mode moves event starts toward one shared major-grid column, preserves authored event order, and rejects broad movement without a concrete readability gain. Existing generated routes are compared using their exact planned waypoint curves; intentional downstream X expansion is not misclassified as damage.
- The Blueprint is marked modified and the graph is notified once after a successful format.

## Other graph editors

Behavior Trees, Materials, Niagara, PCG, Sound Cues, and other enabled graph types retain the generic layered formatter. Its deterministic ordering, crossing baseline, conflict detection, median calculation, disconnected orientation, and parameter grouping have been repaired. The K2-only grid, pure-provider, and reroute semantics are not imposed on graph schemas that do not support them.

## Installing

Clone or download this fork into `[ProjectRoot]/Plugins/GraphFormatter`, then restart the editor. A source build requires the normal Unreal Engine C++ toolchain. The [original project's releases](https://github.com/howaajin/graphformatter/releases) and [Marketplace page](https://www.unrealengine.com/marketplace/graph-formatter) provide the upstream legacy plugin; they do not necessarily include this fork's semantic K2 formatter or router.

## Technical background

The generic formatter and new K2 core draw on layered graph drawing and port-aware coordinate assignment:

- [Layered graph drawing](https://en.wikipedia.org/wiki/Layered_graph_drawing)
- [Fast and Simple Horizontal Coordinate Assignment](https://link.springer.com/chapter/10.1007/3-540-45848-4_3)
- [Size- and Port-Aware Horizontal Node Coordinate Assignment](https://link.springer.com/chapter/10.1007/978-3-319-27261-0_12)

The K2 core additionally uses deterministic strongly connected component condensation, longest-path ranking, virtual long-edge vertices, constrained crossing reduction, alignment blocks, and component packing. It is engine-state independent and covered by automation tests. A separate [authored Blueprint regression corpus](Docs/BLUEPRINT_CORPUS.md) formats transient copies of frequently/recently edited production graphs and enforces topology, readability, movement, routing, source-immutability, and second-pass stability gates.

The reason the production formatter owns a native core instead of depending on ELK, Graphviz, OGDF, MSAGL, or dagre is documented in the [architecture and ecosystem decision report](Docs/ULTIMATE_FORMATTER.md#ecosystem-and-license-decision-matrix). Adaptagrams/libavoid and elkjs are present only as optional bakeoff oracles so their results can be judged on real graphs without making either a production-layout dependency. The report also lists current limitations and the remaining work required for globally optimized, incremental "god mode" routing.

For upstream documentation and support, see the [Graph Formatter wiki](https://github.com/howaajin/graphformatter/wiki) and [issue tracker](https://github.com/howaajin/graphformatter/issues).
