# GraphFormatter: team introduction

## What it does

GraphFormatter lays out Blueprint graphs. It puts each event or function and the
nodes it reaches (an event group) in its own band. The main execution line is a
straight row; extra Branch, Sequence and loop outputs go on rows below it. Inputs
stack under the node that reads them. It can also add reroute nodes where a wire
would pass under a node, run backward, or cross other wires.

It never changes what is connected to what. If a format fails part way, the graph
is put back as it was.

## Buttons

In the Blueprint editor toolbar (icons only; hover for the name):

| Button | What it does |
|---|---|
| Format Graph | Lays out the graph (or the selected nodes) with the folder's rules. |
| Format arrow | + Route Wires (add reroute nodes), Without New Reroutes, + Local Variables (disabled, not implemented), Compare A/B/C/D. |
| Compare A/B/C/D | Opens a blind side-by-side of four formatters on a copy. Your graph is not changed. |
| Tidy Graph (broom) | Keeps each event group where you put it and repairs overlaps and wires. |
| Tidy arrow | The same three wire choices for Tidy. |
| Flat Spline Rendering | Draws wires the other way from the folder's `WireDrawing` rule. Moves nothing. This editor session only; nothing is saved. |

Other graph editors (Material, Sound Cue, Behavior Tree and others) show only Format.

Shift+E (Place block) places the selected nodes next to the nodes they connect to.

## Undo

Every format is one undo step (Ctrl+Z). If the result scores worse than your
layout, a notice appears for 12 seconds with an Undo button and both scores.
The button undoes only while the format is still the last undo step. Details go
to the Output Log under LogGraphFormatter.

## Style files (.graph-format)

Formatting values come only from `.graph-format` files. There are no per-user
settings. The rules work like `.clang-format`:

1. The nearest `.graph-format` from the asset's folder upward decides.
2. `InheritParentConfig = true` applies the file on top of the next file up.
   Without it, the file replaces every file above it.
3. `DisableFormat = true` turns formatting off for that folder and below.

The project file is `Labrador/.graph-format`. It lists every key with one line of
help. To keep authored layouts in one folder, add a file there:

```text
InheritParentConfig = true
LayoutMode = PreserveHumanLayout
```

An invalid file is refused: nothing is formatted and the Output Log names each bad line.

## Console commands

| Command | Use |
|---|---|
| `GraphFormatter.ShowSettings` | Prints every key, its value, the file and line that set it, the default and help. |
| `GraphFormatter.ShowSettings /Game/Some/Folder` | Same, for the style that applies in that folder. |
| `GraphFormatter.Scorecard` | Developer tool: formats copies of many graphs and writes JSON scores. |

`GraphFormatter.Experiment.*` switches are for trying layout ideas. They are not
part of the style. All are off by default, except `StraightOutputChoice`, which
defaults to `MostNodes` (the normal behaviour).

## Known limits

- Five corpus tests fail on current project assets: wires under nodes, one
  node overlap, a main execution wire that is not straight, one reroute off its
  pin column, and the major-grid X rule in PreserveHumanLayout.
- Three live-editor tests need a real GPU. They fail under `-nullrhi`.
- Second format: with the default style, 0 of 2,352 project graphs changed in
  the scorecard's second pass. With `PreserveHumanLayout`, 8 of 2,352 still
  change. This is a scorecard measurement, not a live-editor test.

## More detail

- `Docs/FORMATTING_STYLES.md`: every style key and its history.
- `Docs/DOCUMENT_LAYOUT_RULES.md`: the layout rules the tests check.
- `Docs/SCORECARD.md`: how graphs are scored.
