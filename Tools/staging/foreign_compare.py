"""Compare authored-reroute foreign counts between a rule-off and a rule-on scorecard run.

Usage: foreign_compare.py OFF_RUN ON_RUN
Lists graphs where authored reroutes sit in a comment holding none of their ends with the rule off.
"""
import importlib.util
import json
import pathlib
import sys

spec = importlib.util.spec_from_file_location("fr", pathlib.Path(__file__).with_name("foreign_reroutes.py"))
fr = importlib.util.module_from_spec(spec)
sys.argv, saved = [sys.argv[0], "."], sys.argv
try:
    spec.loader.exec_module(fr)
except SystemExit:
    pass
sys.argv = saved


def authored_foreign(state):
    nodes = {n["id"]: n for n in state.get("nodes", []) if "id" in n}
    comments = [fr.box(n) for n in nodes.values() if n.get("kind") == "comment"]
    count = 0
    for centres, ends in fr.knot_nets(nodes, state.get("wires", [])):
        end_boxes = [fr.box(nodes[e]) for e in ends if e in nodes]
        for x, y in centres:
            count += sum(1 for c in comments if fr.point_inside(c, x, y) and not any(fr.box_inside(c, e) for e in end_boxes))
    return count


def load(run):
    out = {}
    for f in pathlib.Path(run).glob("**/*.json"):
        r = json.loads(f.read_text(encoding="utf-8"))
        if "after" in r:
            out[(r["asset"], r["graph"])] = (authored_foreign(r["after"]), r["second_pass"].get("status") if r.get("second_pass") else None)
    return out


off, on = load(sys.argv[1]), load(sys.argv[2])
rows = sorted(((off[k][0], on.get(k, (None, None))[0], on.get(k, (None, None))[1], k) for k in off if off[k][0] > 0), reverse=True)
for o, n, second, (asset, graph) in rows:
    print(f"off {o:3d}  on {n}  second {second}  {asset}  {graph}")
print("graphs with authored foreign reroutes, rule off:", len(rows))
