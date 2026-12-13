"""Schematic PNG rendering of scorecard graph states.

This draws the formatter's own geometry model (node boxes, rendered wire polylines), not the
Slate graph editor. Node sizes are headless (saved size or the 160x80 fallback), so the picture
shows what the formatter measured, not a pixel-exact editor screenshot.
"""

from __future__ import annotations

import pathlib
from typing import Callable, NamedTuple, Sequence

from PIL import Image, ImageDraw, ImageFont

import scorecard_metrics as metrics

BACKGROUND = (38, 38, 38)
GRID = (52, 52, 52)
TEXT = (235, 235, 235)
KIND_FILL = {
    "entry": (122, 40, 40),
    "exec": (40, 72, 120),
    "pure": (40, 104, 60),
    "knot": (200, 180, 60),
    "comment": (70, 70, 70),
}
EXEC_WIRE = (240, 240, 240)
DATA_WIRE = (120, 170, 230)
INPUT_WIRE = (90, 120, 150)
BACKWARD_WIRE = (255, 110, 40)
THROUGH_WIRE = (255, 60, 220)
ELLIPSIS = "..."


class Panel(NamedTuple):
    state: dict
    title: str
    cell: float = 128.0


def as_panel(side: Sequence, cell: float) -> Panel:
    """A (state, title, cell) side as given, or a (state, title) side drawn with cell."""
    return Panel(side[0], side[1], float(side[2])) if len(side) >= 3 else Panel(side[0], side[1], cell)


def fit_label(text: str, width: float, measure: Callable[[str], float]) -> str:
    """text when it fits; else its longest prefix plus ELLIPSIS that fits; "" when not even ELLIPSIS fits."""
    if text and measure(text) <= width:
        return text
    if not text or measure(ELLIPSIS) > width:
        return ""
    shortened = (text[:end] + ELLIPSIS for end in range(len(text) - 1, -1, -1))
    return next((label for label in shortened if measure(label) <= width), "")


def _font(size: int):
    for name in ("segoeui.ttf", "arial.ttf", "DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default()


def _bounds(states: list[dict]) -> tuple[float, float, float, float]:
    xs, ys = [], []
    for state in states:
        for n in state.get("nodes", []):
            if n.get("kind") == "comment":
                continue
            xs += [n["x"], n["x"] + n["w"]]
            ys += [n["y"], n["y"] + n["h"]]
        for w in state.get("wires", []):
            for p in w.get("points", []):
                xs.append(p[0])
                ys.append(p[1])
    if not xs:
        return 0.0, 0.0, 1.0, 1.0
    margin = 64.0
    return min(xs) - margin, min(ys) - margin, max(xs) + margin, max(ys) + margin


def _wire_flags(state: dict) -> dict[int, str]:
    """Index of wires that are backward or pass through a node, for highlighting.

    Input wires (from a stacked pure input to its reader) are exempt, as in the metrics.
    """
    semantic = [n for n in state.get("nodes", []) if n.get("kind") in metrics.SEMANTIC_KINDS]
    kinds = {n["id"]: n.get("kind") for n in state.get("nodes", []) if "id" in n}
    flags: dict[int, str] = {}
    for index, w in enumerate(state.get("wires", [])):
        if metrics._is_input_wire(w, kinds):
            flags[index] = "input"
            continue
        pts = w.get("points", [])
        if len(pts) < 2:
            continue
        for n in semantic:
            if n["id"] in (w["from"], w["to"]):
                continue
            rect = (n["x"], n["y"], n["x"] + n["w"], n["y"] + n["h"])
            if any(metrics._segment_hits_rect(pts[k - 1], pts[k], rect) for k in range(1, len(pts))):
                flags[index] = "through"
                break
        if index not in flags and pts[-1][0] < pts[0][0] - metrics.EPS:
            flags[index] = "backward"
    return flags


def render_panel(state: dict, title: str, subtitle: str, bounds: tuple, scale: float, cell: float = 128.0) -> Image.Image:
    x0, y0, x1, y1 = bounds
    width = max(200, int((x1 - x0) * scale))
    header = 54
    height = max(120, int((y1 - y0) * scale)) + header
    image = Image.new("RGB", (width, height), BACKGROUND)
    draw = ImageDraw.Draw(image)

    def to_px(x: float, y: float) -> tuple[float, float]:
        return (x - x0) * scale, (y - y0) * scale + header

    if cell * scale >= 6:
        start = (x0 // cell) * cell
        x = start
        while x <= x1:
            px = to_px(x, y0)[0]
            draw.line([(px, header), (px, height)], fill=GRID)
            x += cell
        y = (y0 // cell) * cell
        while y <= y1:
            py = to_px(x0, y)[1]
            draw.line([(0, py), (width, py)], fill=GRID)
            y += cell

    label_font = _font(max(9, min(14, int(11 * scale * 2))))
    for n in state.get("nodes", []):
        if n.get("kind") != "comment":
            continue
        a, b = to_px(n["x"], n["y"]), to_px(n["x"] + n["w"], n["y"] + n["h"])
        draw.rectangle([a, b], outline=(90, 90, 90), width=1)

    flags = _wire_flags(state)
    for index, w in enumerate(state.get("wires", [])):
        pts = [to_px(*p) for p in w.get("points", [])]
        if len(pts) < 2:
            continue
        flag = flags.get(index)
        if flag == "input":
            draw.line(pts, fill=INPUT_WIRE, width=1)
            continue
        colour = THROUGH_WIRE if flag == "through" else BACKWARD_WIRE if flag == "backward" else EXEC_WIRE if w["exec"] else DATA_WIRE
        draw.line(pts, fill=colour, width=3 if w["exec"] or flag else 2)

    for n in state.get("nodes", []):
        kind = n.get("kind")
        if kind == "comment":
            continue
        a, b = to_px(n["x"], n["y"]), to_px(n["x"] + n["w"], n["y"] + n["h"])
        if kind == "knot":
            cx, cy = (a[0] + b[0]) / 2, (a[1] + b[1]) / 2
            r = max(3, 5 * scale * 2)
            draw.ellipse([cx - r, cy - r, cx + r, cy + r], fill=KIND_FILL["knot"])
            continue
        draw.rectangle([a, b], fill=KIND_FILL.get(kind, (80, 80, 80)), outline=(200, 200, 200), width=1)
        box_width = b[0] - a[0] - 6
        if box_width <= 12 or b[1] - a[1] <= 12:
            continue
        title = n.get("title") or n.get("name", "")
        label = fit_label(title, box_width, lambda text: draw.textlength(text, font=label_font))
        if label:
            draw.text((a[0] + 3, a[1] + 2), label, fill=TEXT, font=label_font)

    draw.rectangle([0, 0, width, header - 4], fill=(28, 28, 28))
    draw.text((8, 4), title, fill=TEXT, font=_font(18))
    draw.text((8, 28), subtitle, fill=(190, 190, 190), font=_font(13))
    return image


def summary_line(state: dict, cell: float) -> str:
    m = metrics.measure(state, cell=cell)
    return (
        f"overlaps {m['overlaps']}  wire-under-node {m['wire_through_node']}  "
        f"crossings {m['crossings_total']}  backward data {m['backward_data']} ({m['backward_data_distance']:.0f})  "
        f"backward exec {m['backward_exec']}  knots {m['knots_total']}"
    )


def render_comparison(left: Sequence, right: Sequence, out: pathlib.Path, cell: float = 128.0, max_width: int = 3200) -> pathlib.Path:
    """Render two states side by side on one shared scale and write a PNG. Each side is (state, title, cell) or
    (state, title), which uses cell."""
    sides = [as_panel(left, cell), as_panel(right, cell)]
    bounds = [_bounds([side.state]) for side in sides]
    widths = [b[2] - b[0] for b in bounds]
    heights = [b[3] - b[1] for b in bounds]
    scale = min(1.0, (max_width / 2) / max(widths), 1800 / max(heights))
    panels = [
        render_panel(side.state, side.title, summary_line(side.state, side.cell), b, scale, side.cell)
        for side, b in zip(sides, bounds)
    ]
    gap = 12
    image = Image.new("RGB", (panels[0].width + gap + panels[1].width, max(p.height for p in panels)), (20, 20, 20))
    image.paste(panels[0], (0, 0))
    image.paste(panels[1], (panels[0].width + gap, 0))
    legend = _font(13)
    draw = ImageDraw.Draw(image)
    draw.text(
        (8, image.height - 20),
        "white exec, blue data, thin grey-blue input wire (exempt), orange backward, magenta through a node; "
        "red entry, blue statement, green pure, yellow reroute",
        fill=(170, 170, 170),
        font=legend,
    )
    out.parent.mkdir(parents=True, exist_ok=True)
    image.save(out)
    return out
