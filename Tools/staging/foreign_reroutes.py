"""Count reroutes inside a comment that holds none of their ends, per graph, in a scorecard run.

Usage: foreign_reroutes.py RUN_DIR [TOP]
Mirrors CountForeignReroutes in K2BlueprintCorpusTests.cpp: authored knot nets from knot nodes,
generated routes from the interior points of their logical polyline.
"""
import json
import pathlib
import sys
from collections import Counter

KNOT_W, KNOT_H = 42.0, 24.0


def box(node):
    w = node.get("w") or KNOT_W
    h = node.get("h") or KNOT_H
    return (node["x"], node["y"], node["x"] + w, node["y"] + h)


def point_inside(b, x, y):
    return b[0] < x < b[2] and b[1] < y < b[3]


def box_inside(outer, inner):
    return point_inside(outer, inner[0], inner[1]) and point_inside(outer, inner[2], inner[3])


def knot_nets(nodes, wires):
    knots = {i for i, n in nodes.items() if n.get("kind") == "knot"}
    links = {k: set() for k in knots}
    ends = {k: set() for k in knots}
    for w in wires:
        a, b = w.get("from"), w.get("to")
        for x, y in ((a, b), (b, a)):
            if x in knots:
                (links[x] if y in knots else ends[x]).add(y)
    seen, nets = set(), []
    for k in knots:
        if k in seen:
            continue
        stack, members, net_ends = [k], [], set()
        seen.add(k)
        while stack:
            c = stack.pop()
            members.append(c)
            net_ends |= ends[c]
            for o in links[c] - seen:
                seen.add(o)
                stack.append(o)
        centres = [((box(nodes[m])[0] + box(nodes[m])[2]) / 2, (box(nodes[m])[1] + box(nodes[m])[3]) / 2) for m in members]
        nets.append((centres, net_ends))
    return nets


def generated_nets(wires):
    for w in wires:
        if not w.get("knots"):
            continue
        logical = w.get("logical") or []
        yield ([tuple(p) for p in logical[1:-1]], {w.get("from"), w.get("to")})


def count_foreign(state):
    nodes = {n["id"]: n for n in state.get("nodes", []) if "id" in n}
    comments = [box(n) for n in nodes.values() if n.get("kind") == "comment"]
    foreign = 0
    for centres, ends in list(knot_nets(nodes, state.get("wires", []))) + list(generated_nets(state.get("wires", []))):
        end_boxes = [box(nodes[e]) for e in ends if e in nodes]
        for x, y in centres:
            for c in comments:
                if point_inside(c, x, y) and not any(box_inside(c, e) for e in end_boxes):
                    foreign += 1
    return foreign


def main():
    run = pathlib.Path(sys.argv[1])
    top = int(sys.argv[2]) if len(sys.argv) > 2 else 20
    kinds, rows = Counter(), []
    for f in sorted(run.glob("**/*.json")):
        record = json.loads(f.read_text(encoding="utf-8"))
        if "after" not in record:
            continue
        kinds.update(n.get("kind") for n in record["after"].get("nodes", []))
        rows.append((count_foreign(record["after"]), count_foreign(record["before"]), record["asset"], record["graph"]))
    print("kinds", dict(kinds))
    rows.sort(reverse=True)
    for after, before, asset, graph in rows[:top]:
        print(f"{after:4d} (before {before:3d})  {asset}  {graph}")
    print("graphs with foreign reroutes after:", sum(1 for r in rows if r[0] > 0))


main()
