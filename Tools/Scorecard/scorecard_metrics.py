"""Readability and flow metrics for one Blueprint graph state.

A state is {"nodes": [...], "wires": [...]} as written by the GraphFormatter.Scorecard console
command. Nodes carry x, y, w, h and kind (entry, exec, pure, knot, comment); wires carry their
rendered polyline "points" (Kismet spline approximation, through generated reroutes), "exec",
"primary" and "knots". Every metric is computed independently of the formatter's own gate.
"""

from __future__ import annotations

import math
from typing import Iterable

EPS = 1.0
SEMANTIC_KINDS = {"entry", "exec", "pure"}

# Direction of improvement; metrics not listed are informational.
LOWER_IS_BETTER = {
    "overlaps",
    "buried_knots",
    "wire_through_node",
    "crossings_exec_exec",
    "crossings_exec_data",
    "crossings_data_data",
    "crossings_total",
    "backward_exec",
    "backward_exec_distance",
    "backward_data",
    "backward_data_distance",
    "wire_length_total",
    "wire_length_p95",
    "wire_length_max",
    "long_wires",
    "input_wire_excess",
    "knots_total",
    "tight_gaps",
    "tight_gaps_vertical",
    "primary_exec_bent",
    "crossing_penalty",
    "readability_penalty",
    "first_root_x_offset",
    "displacement_mean",
    "displacement_max",
    "moved_ratio",
    "second_pass_moved",
    # Owner conventions (conventions()); counts of violations, not part of readability_penalty.
    "self_input_not_above",
    "self_upstream_not_above",
    "input_not_below",
    "input_upstream_not_below",
    "reroute_not_straight",
    "reroute_not_on_target_column",
    "reroute_lane_wrong_side",
    "reroute_lane_tight",
    "reroute_off_grid",
}
CONVENTION_KEYS = (
    "self_input_not_above",
    "self_upstream_not_above",
    "input_not_below",
    "input_upstream_not_below",
    "reroute_not_straight",
    "reroute_not_on_target_column",
    "reroute_lane_wrong_side",
    "reroute_lane_tight",
    "reroute_off_grid",
)
SELF_PIN = "self"
# Distance a reroute may sit from its target pin's X and still count as on that column.
REROUTE_COLUMN_TOLERANCE = 32.0
HIGHER_IS_BETTER = {
    "forward_wire_ratio",
    "primary_exec_straight_ratio",
    "on_major_grid_ratio",
    "roots_left_aligned_ratio",
    "orthogonal_order_preserved",
    "crossing_angle_mean_deg",
}

# Mirrors Private/K2/K2ReadabilityScore.h. Untuned; one backward data wire = 1.5.
WEIGHTS = {
    "crossings_exec_exec": 1.0,
    "crossings_exec_data": 0.5,
    "crossings_data_data": 0.25,
    "overlaps": 8.0,
    # The formatter gate counts a reroute buried in a node as an overlap pair.
    "buried_knots": 8.0,
    "wire_through_node": 4.0,
    "backward_exec": 4.0,
    "primary_exec_bent": 2.0,
    "tight_gaps": 2.0,
    "backward_data": 1.5,
}
CROSSING_KEYS = ("crossings_exec_exec", "crossings_exec_data", "crossings_data_data")
BACKWARD_DATA_PER_CELL = 0.25
ADDED_CROSSING_GROWTH = 0.25
# Penalty-only terms; the crossing trade-off does not use them (ReadabilityWeights::LongWire...).
LONG_WIRE_CELLS = 12.0
LONG_WIRE = 1.0
INPUT_WIRE_SLACK_CELLS = 4.0
INPUT_WIRE_EXCESS_PER_CELL = 0.25


def _weighted(values: dict, keys) -> float:
    return sum(WEIGHTS[k] * (values.get(k) or 0) for k in keys)


def readability_penalty(values: dict, cell: float = 128.0) -> float:
    """Lower is better; layout area is deliberately not a term."""
    return (
        _weighted(values, WEIGHTS)
        + BACKWARD_DATA_PER_CELL * (values.get("backward_data_distance") or 0) / cell
        + LONG_WIRE * (values.get("long_wires") or 0)
        + INPUT_WIRE_EXCESS_PER_CELL * (values.get("input_wire_excess") or 0) / cell
    )


def crossing_tradeoff(before: dict, after: dict, cell: float = 128.0) -> dict:
    """Same rule as the formatter gate: added crossings must be paid for by other gains."""
    deltas = {k: (after.get(k) or 0) - (before.get(k) or 0) for k in CROSSING_KEYS}
    added_count = sum(max(0, d) for d in deltas.values())
    added = sum(WEIGHTS[k] * max(0, d) for k, d in deltas.items())
    removed = sum(WEIGHTS[k] * max(0, -d) for k, d in deltas.items())
    crossing_cost = added * (1.0 + ADDED_CROSSING_GROWTH * added_count) - removed
    other_keys = [k for k in WEIGHTS if k not in CROSSING_KEYS]
    other = sum(WEIGHTS[k] * ((after.get(k) or 0) - (before.get(k) or 0)) for k in other_keys)
    other += BACKWARD_DATA_PER_CELL * ((after.get("backward_data_distance") or 0) - (before.get("backward_data_distance") or 0)) / cell
    net = crossing_cost + other
    return {
        "added_crossings": added_count,
        "crossing_cost": crossing_cost,
        "other_cost": other,
        "net": net,
        "accepted": added_count == 0 or net < 0.0,
    }


def _is_input_wire(wire: dict, kinds: dict) -> bool:
    """Mirrors Private/K2/K2InputWire.h; dumps without the flag fall back to the source kind."""
    if wire.get("exec"):
        return False
    if "input" in wire:
        return bool(wire["input"])
    return kinds.get(wire.get("from")) == "pure"


def _is_stacked_input(node: dict) -> bool:
    """Mirrors IsStackedInputSource; dumps without the flag fall back to the node kind."""
    return bool(node.get("stacked_input", node.get("kind") == "pure"))


def _semantic(nodes: Iterable[dict]) -> list[dict]:
    return [n for n in nodes if n.get("kind") in SEMANTIC_KINDS]


def _rect(n: dict) -> tuple[float, float, float, float]:
    return n["x"], n["y"], n["x"] + n["w"], n["y"] + n["h"]


def _interiors_overlap(a: dict, b: dict) -> bool:
    ax0, ay0, ax1, ay1 = _rect(a)
    bx0, by0, bx1, by1 = _rect(b)
    return ax0 < bx1 - EPS and bx0 < ax1 - EPS and ay0 < by1 - EPS and by0 < ay1 - EPS


def _segment_hits_rect(p: tuple, q: tuple, rect: tuple) -> bool:
    """Liang-Barsky clip of segment pq against the rect shrunk by EPS (interior only)."""
    x0, y0, x1, y1 = rect[0] + EPS, rect[1] + EPS, rect[2] - EPS, rect[3] - EPS
    if x0 >= x1 or y0 >= y1:
        return False
    dx, dy = q[0] - p[0], q[1] - p[1]
    t0, t1 = 0.0, 1.0
    for pk, qk in ((-dx, p[0] - x0), (dx, x1 - p[0]), (-dy, p[1] - y0), (dy, y1 - p[1])):
        if pk == 0:
            if qk < 0:
                return False
            continue
        t = qk / pk
        if pk < 0:
            t0 = max(t0, t)
        else:
            t1 = min(t1, t)
        if t0 > t1:
            return False
    return t1 - t0 > 1e-9


def _bbox(points: list) -> tuple[float, float, float, float]:
    xs = [p[0] for p in points]
    ys = [p[1] for p in points]
    return min(xs), min(ys), max(xs), max(ys)


def _bboxes_touch(a: tuple, b: tuple) -> bool:
    return a[0] <= b[2] and b[0] <= a[2] and a[1] <= b[3] and b[1] <= a[3]


def _segment_intersection(p1, p2, p3, p4):
    """Proper intersection point of two segments, or None."""
    d1x, d1y = p2[0] - p1[0], p2[1] - p1[1]
    d2x, d2y = p4[0] - p3[0], p4[1] - p3[1]
    denom = d1x * d2y - d1y * d2x
    if abs(denom) < 1e-12:
        return None
    t = ((p3[0] - p1[0]) * d2y - (p3[1] - p1[1]) * d2x) / denom
    u = ((p3[0] - p1[0]) * d1y - (p3[1] - p1[1]) * d1x) / denom
    if 0.0 <= t <= 1.0 and 0.0 <= u <= 1.0:
        return (p1[0] + t * d1x, p1[1] + t * d1y), (d1x, d1y), (d2x, d2y)
    return None


def _near(a, b, tolerance=2.0) -> bool:
    return abs(a[0] - b[0]) <= tolerance and abs(a[1] - b[1]) <= tolerance


def _polyline_length(points: list) -> float:
    return sum(math.dist(points[i - 1], points[i]) for i in range(1, len(points)))


def _percentile(values: list[float], fraction: float) -> float:
    if not values:
        return 0.0
    ordered = sorted(values)
    index = min(len(ordered) - 1, max(0, math.ceil(fraction * len(ordered)) - 1))
    return ordered[index]


def _crossings(wires: list[dict]) -> dict:
    counts = {"exec_exec": 0, "exec_data": 0, "data_data": 0}
    angles: list[float] = []
    boxes = [_bbox(w["points"]) if len(w["points"]) >= 2 else None for w in wires]
    for i, first in enumerate(wires):
        if boxes[i] is None:
            continue
        for j in range(i + 1, len(wires)):
            second = wires[j]
            if boxes[j] is None or not _bboxes_touch(boxes[i], boxes[j]):
                continue
            terminals = [
                t
                for t in (first["points"][0], first["points"][-1])
                if any(_near(t, s) for s in (second["points"][0], second["points"][-1]))
            ]
            pa, pb = first["points"], second["points"]
            for a in range(1, len(pa)):
                seg_a = (pa[a - 1], pa[a])
                box_a = _bbox(seg_a)
                for b in range(1, len(pb)):
                    seg_b = (pb[b - 1], pb[b])
                    if not _bboxes_touch(box_a, _bbox(seg_b)):
                        continue
                    hit = _segment_intersection(seg_a[0], seg_a[1], seg_b[0], seg_b[1])
                    if hit is None or any(_near(hit[0], t) for t in terminals):
                        continue
                    kind = (
                        "exec_exec"
                        if first["exec"] and second["exec"]
                        else ("data_data" if not first["exec"] and not second["exec"] else "exec_data")
                    )
                    counts[kind] += 1
                    (ux, uy), (vx, vy) = hit[1], hit[2]
                    cosine = abs(ux * vx + uy * vy) / max(1e-12, math.hypot(ux, uy) * math.hypot(vx, vy))
                    angles.append(math.degrees(math.acos(min(1.0, cosine))))
    return {
        "crossings_exec_exec": counts["exec_exec"],
        "crossings_exec_data": counts["exec_data"],
        "crossings_data_data": counts["data_data"],
        "crossings_total": sum(counts.values()),
        "crossing_angle_mean_deg": sum(angles) / len(angles) if angles else None,
    }


def measure(state: dict, cell: float = 128.0, long_wire_cells: float = LONG_WIRE_CELLS) -> dict:
    nodes = state.get("nodes", [])
    wires = [w for w in state.get("wires", []) if len(w.get("points", [])) >= 2]
    semantic = _semantic(nodes)
    result: dict = {"nodes": len(semantic), "wires": len(wires)}

    result["overlaps"] = sum(
        1 for i, a in enumerate(semantic) for b in semantic[i + 1 :] if _interiors_overlap(a, b)
    )

    knots = [n for n in nodes if n.get("kind") == "knot"]
    buried = 0
    for k in knots:
        cx, cy = k["x"] + k["w"] / 2, k["y"] + k["h"] / 2
        for n in semantic:
            x0, y0, x1, y1 = _rect(n)
            if x0 + EPS < cx < x1 - EPS and y0 + EPS < cy < y1 - EPS:
                buried += 1
                break
    result["buried_knots"] = buried

    kinds = {n["id"]: n.get("kind") for n in nodes if "id" in n}
    input_wires = [_is_input_wire(w, kinds) for w in wires]
    result["input_wires"] = sum(input_wires)

    hits = 0
    for w, is_input in zip(wires, input_wires):
        if is_input:
            continue
        box = _bbox(w["points"])
        for n in semantic:
            if n["id"] in (w["from"], w["to"]):
                continue
            rect = _rect(n)
            if not _bboxes_touch(box, rect):
                continue
            pts = w["points"]
            if any(_segment_hits_rect(pts[k - 1], pts[k], rect) for k in range(1, len(pts))):
                hits += 1
    result["wire_through_node"] = hits
    result.update(_crossings(wires))

    backward = {"exec": [0, 0.0], "data": [0, 0.0]}
    forward = 0
    for w, is_input in zip(wires, input_wires):
        start, end = w["points"][0], w["points"][-1]
        key = "exec" if w["exec"] else "data"
        if is_input:
            continue
        if end[0] < start[0] - EPS:
            backward[key][0] += 1
            backward[key][1] += start[0] - end[0]
        elif end[0] > start[0] + EPS:
            forward += 1
    result["backward_exec"], result["backward_exec_distance"] = backward["exec"]
    result["backward_data"], result["backward_data_distance"] = backward["data"]
    directed = len(wires) - result["input_wires"]
    result["forward_wire_ratio"] = forward / directed if directed else None

    primary = [w for w in wires if w["exec"] and w.get("primary")]
    straight = [w for w in primary if abs(w["points"][-1][1] - w["points"][0][1]) <= EPS and not w.get("knots")]
    result["primary_exec_straight_ratio"] = len(straight) / len(primary) if primary else None
    result["primary_exec_bent"] = len(primary) - len(straight)

    lengths = [_polyline_length(w["points"]) for w in wires]
    result["wire_length_total"] = sum(lengths)
    result["wire_length_mean"] = sum(lengths) / len(lengths) if lengths else 0.0
    result["wire_length_p95"] = _percentile(lengths, 0.95)
    result["wire_length_max"] = max(lengths, default=0.0)
    result["long_wires"] = sum(1 for length in lengths if length > long_wire_cells * cell)
    result["input_wire_excess"] = sum(
        max(0.0, math.dist(w["points"][0], w["points"][-1]) - INPUT_WIRE_SLACK_CELLS * cell)
        for w, is_input in zip(wires, input_wires)
        if is_input
    )
    result["knots_total"] = sum(int(w.get("knots", 0)) for w in wires)

    if semantic:
        x0 = min(n["x"] for n in semantic)
        y0 = min(n["y"] for n in semantic)
        x1 = max(n["x"] + n["w"] for n in semantic)
        y1 = max(n["y"] + n["h"] for n in semantic)
        area = max(1.0, (x1 - x0) * (y1 - y0))
        result["bbox_area"] = area
        result["aspect_ratio"] = (x1 - x0) / max(1.0, y1 - y0)
        result["area_per_node"] = area / len(semantic)
        result["ink_density"] = sum(n["w"] * n["h"] for n in semantic) / area
        on_grid = [n for n in semantic if abs(n["x"] % cell) < EPS and abs(n["y"] % cell) < EPS]
        result["on_major_grid_ratio"] = len(on_grid) / len(semantic)
    else:
        result.update(bbox_area=0.0, aspect_ratio=None, area_per_node=None, ink_density=None, on_major_grid_ratio=None)

    tight_h = tight_v = 0
    for i, a in enumerate(semantic):
        ax0, ay0, ax1, ay1 = _rect(a)
        for b in semantic[i + 1 :]:
            bx0, by0, bx1, by1 = _rect(b)
            # Rule 6 packs stacked inputs a microgrid apart; only the gate's exemption is mirrored.
            if _is_stacked_input(a) and _is_stacked_input(b):
                continue
            if ay0 < by1 - EPS and by0 < ay1 - EPS:
                gap = max(bx0 - ax1, ax0 - bx1)
                tight_h += 1 if -EPS <= gap < cell - EPS else 0
            if ax0 < bx1 - EPS and bx0 < ax1 - EPS:
                gap = max(by0 - ay1, ay0 - by1)
                tight_v += 1 if -EPS <= gap < cell - EPS else 0
    result["tight_gaps"] = tight_h
    result["tight_gaps_vertical"] = tight_v
    result["crossing_penalty"] = _weighted(result, CROSSING_KEYS)
    result["readability_penalty"] = readability_penalty(result, cell)

    result.update(conventions(state, cell))

    roots = [n for n in nodes if n.get("kind") == "entry"]
    if roots:
        left = min(r["x"] for r in roots)
        first = min(roots, key=lambda r: (r["y"], r["x"]))
        result["first_root_x_offset"] = first["x"] - left
        result["roots_left_aligned_ratio"] = sum(1 for r in roots if abs(r["x"] - left) < EPS) / len(roots)
        result["roots"] = len(roots)
    else:
        result.update(first_root_x_offset=None, roots_left_aligned_ratio=None, roots=0)
    return result


def _reroute_routes(state: dict) -> list[dict]:
    """Each logical wire that passes through reroutes: its source and target pins and knot centres.

    Generated routes are single records with a "logical" polyline (pins at both ends); authored
    reroutes are knot nodes, so their wires are chained here. A fan-out knot yields one route per
    reached target.
    """
    nodes = {n["id"]: n for n in state.get("nodes", []) if "id" in n}
    wires = [w for w in state.get("wires", []) if len(w.get("points", [])) >= 2]
    is_knot = {i for i, n in nodes.items() if n.get("kind") == "knot"}
    outgoing: dict[str, list[dict]] = {}
    for w in wires:
        outgoing.setdefault(w["from"], []).append(w)
    routes = []
    for w in wires:
        if w["from"] in is_knot:
            continue
        if w["to"] not in is_knot:
            logical = w.get("logical") or []
            if int(w.get("knots", 0)) > 0 and len(logical) >= 3:
                routes.append({"wire": w, "target": w["to"], "to_pin": w.get("to_pin"), "points": logical, "knots": logical[1:-1]})
            continue
        stack = [(w, [w["points"][0]], [], {w["to"]})]
        while stack:
            edge, points, knots, seen = stack.pop()
            knot = nodes[edge["to"]]
            centre = [knot["x"] + knot["w"] / 2, knot["y"] + knot["h"] / 2]
            for nxt in outgoing.get(edge["to"], []):
                if nxt["to"] in is_knot:
                    if nxt["to"] not in seen:
                        stack.append((nxt, points + [centre], knots + [centre], seen | {nxt["to"]}))
                    continue
                end = nxt["points"][-1]
                routes.append(
                    {"wire": w, "target": nxt["to"], "to_pin": nxt.get("to_pin"), "points": points + [centre, end], "knots": knots + [centre]}
                )
    return routes


def conventions(state: dict, cell: float = 128.0) -> dict:
    """Violations of the owner's drawing conventions (Docs/FORMATTING_STYLES.md, owner rules).

    Inputs follow the direction they leave their execution reader in: a pure provider feeding an
    execution node's Target (`self`) pin sits above that node, and so does everything feeding that
    provider; any other pure input of an execution node sits below at least one of its execution
    readers, and so does everything feeding it (a Target input of a lower input continues down).
    Reroutes: knot-to-knot runs are straight; the knot next to
    the target is on the target pin's column; the lane runs below its endpoints, or above for a
    `self` target; a knot or run keeps one cell clear of nodes it passes; knots sit on a grid row.
    """
    nodes = {n["id"]: n for n in state.get("nodes", []) if "id" in n}
    semantic = [n for n in nodes.values() if n.get("kind") in SEMANTIC_KINDS]
    wires = [w for w in state.get("wires", []) if len(w.get("points", [])) >= 2 and not w.get("exec")]
    kind = {i: n.get("kind") for i, n in nodes.items()}

    feeds: dict[str, list[dict]] = {}
    for w in wires:
        feeds.setdefault(w["to"], []).append(w)
    result = dict.fromkeys(CONVENTION_KEYS, 0)

    def above(provider: dict, reader: dict) -> bool:
        return provider["y"] + provider["h"] <= reader["y"] + EPS

    def below(provider: dict, reader: dict) -> bool:
        return provider["y"] >= reader["y"] + reader["h"] - EPS

    def upstream_of(start: str) -> list[str]:
        frontier, seen, found = [start], {start}, []
        while frontier:
            current = frontier.pop()
            for upstream in feeds.get(current, []):
                source = upstream["from"]
                if kind.get(source) != "pure" or source in seen:
                    continue
                seen.add(source)
                found.append(source)
                frontier.append(source)
        return found

    execution = ("exec", "entry")
    self_chain: set[str] = set()
    for w in wires:
        reader = nodes.get(w["to"])
        provider = nodes.get(w["from"])
        if reader is None or provider is None or w.get("to_pin") != SELF_PIN:
            continue
        if kind.get(w["from"]) != "pure" or kind.get(w["to"]) not in execution:
            continue
        self_chain.add(w["from"])
        result["self_input_not_above"] += 0 if above(provider, reader) else 1
        for source in upstream_of(w["from"]):
            self_chain.add(source)
            result["self_upstream_not_above"] += 0 if above(nodes[source], reader) else 1

    readers: dict[str, list[dict]] = {}
    for w in wires:
        if kind.get(w["from"]) == "pure" and kind.get(w["to"]) in execution and w.get("to_pin") != SELF_PIN:
            readers.setdefault(w["from"], []).append(nodes[w["to"]])
    for source, targets in readers.items():
        if source in self_chain:
            continue
        if not any(below(nodes[source], r) for r in targets):
            result["input_not_below"] += 1
        for upstream in upstream_of(source):
            if upstream not in self_chain and not any(below(nodes[upstream], r) for r in targets):
                result["input_upstream_not_below"] += 1

    routes = _reroute_routes(state)
    for route in routes:
        points, knots = route["points"], route["knots"]
        endpoints = {route["wire"]["from"], route["target"]}
        for a, b in zip(knots, knots[1:]):
            if abs(a[0] - b[0]) > EPS and abs(a[1] - b[1]) > EPS:
                result["reroute_not_straight"] += 1
        if abs(knots[-1][0] - points[-1][0]) > REROUTE_COLUMN_TOLERANCE:
            result["reroute_not_on_target_column"] += 1
        lane_y = max(k[1] for k in knots) if route["to_pin"] != SELF_PIN else min(k[1] for k in knots)
        if route["to_pin"] == SELF_PIN:
            wrong = lane_y > points[-1][1] + EPS
        else:
            wrong = lane_y < max(points[0][1], points[-1][1]) - EPS
        result["reroute_lane_wrong_side"] += 1 if wrong else 0
        tight = False
        runs = list(zip(knots, knots[1:])) + [(k, k) for k in knots]
        for a, b in runs:
            x0, x1 = min(a[0], b[0]), max(a[0], b[0])
            y0, y1 = min(a[1], b[1]), max(a[1], b[1])
            for n in semantic:
                if n["id"] in endpoints or n["x"] + n["w"] < x0 - EPS or n["x"] > x1 + EPS:
                    continue
                gap = max(n["y"] - y1, y0 - (n["y"] + n["h"]))
                if gap < cell - EPS:
                    tight = True
                    break
            if tight:
                break
        result["reroute_lane_tight"] += 1 if tight else 0
        result["reroute_off_grid"] += sum(1 for k in knots if abs(((k[1] + cell / 2) % cell) - cell / 2) > EPS)
    result["reroute_routes"] = len(routes)
    return result


def compare_states(before: dict, after: dict) -> dict:
    """Mental-map stability between two states of the same graph (matched by node id)."""
    old = {n["id"]: n for n in _semantic(before.get("nodes", []))}
    new = {n["id"]: n for n in _semantic(after.get("nodes", []))}
    shared = sorted(set(old) & set(new))
    moves = [math.dist((old[i]["x"], old[i]["y"]), (new[i]["x"], new[i]["y"])) for i in shared]

    def sign(value: float) -> int:
        return 0 if abs(value) < EPS else (1 if value > 0 else -1)

    pairs = preserved = 0
    for a in range(len(shared)):
        for b in range(a + 1, len(shared)):
            p, q = shared[a], shared[b]
            pairs += 1
            same_x = sign(old[p]["x"] - old[q]["x"]) == sign(new[p]["x"] - new[q]["x"])
            same_y = sign(old[p]["y"] - old[q]["y"]) == sign(new[p]["y"] - new[q]["y"])
            preserved += 1 if same_x and same_y else 0
    return {
        "matched_nodes": len(shared),
        "moved_ratio": sum(1 for d in moves if d > EPS) / len(moves) if moves else 0.0,
        "displacement_mean": sum(moves) / len(moves) if moves else 0.0,
        "displacement_max": max(moves, default=0.0),
        "orthogonal_order_preserved": preserved / pairs if pairs else 1.0,
    }


def compare_metrics(before: dict, after: dict, tolerance: float = 1e-9) -> dict:
    """Per-metric verdict of after relative to before: better, worse, same or n/a."""
    verdict = {}
    for key in sorted(set(before) | set(after)):
        a, b = before.get(key), after.get(key)
        if key not in LOWER_IS_BETTER and key not in HIGHER_IS_BETTER:
            continue
        if not isinstance(a, (int, float)) or not isinstance(b, (int, float)):
            verdict[key] = "n/a"
            continue
        if abs(a - b) <= tolerance * max(1.0, abs(a), abs(b)):
            verdict[key] = "same"
        elif (b < a) == (key in LOWER_IS_BETTER):
            verdict[key] = "better"
        else:
            verdict[key] = "worse"
    return verdict
