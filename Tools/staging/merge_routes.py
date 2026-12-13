"""List graphs whose generated exec routes end at an exec input that has more than one incoming wire.

Usage: merge_routes.py RUN_DIR [TOP]
Mirrors MergeRouteKnots in FormatTwice (K2BlueprintCorpusTests.cpp), counted per routed wire.
"""
import json
import pathlib
import sys
from collections import Counter

run = pathlib.Path(sys.argv[1])
top = int(sys.argv[2]) if len(sys.argv) > 2 else 20
rows = []
for f in run.glob("**/*.json"):
    record = json.loads(f.read_text(encoding="utf-8"))
    if "after" not in record:
        continue
    wires = [w for w in record["after"].get("wires", []) if w.get("exec")]
    incoming = Counter((w.get("to"), w.get("to_pin")) for w in wires)
    merges = sum(1 for w in wires if w.get("knots") and incoming[(w.get("to"), w.get("to_pin"))] > 1)
    second = (record.get("second_pass") or {}).get("status")
    nodes = len(record["after"].get("nodes", []))
    rows.append((merges, nodes, second, record["asset"], record["graph"]))
rows.sort(key=lambda r: (-r[0], r[1]))
for merges, nodes, second, asset, graph in rows[:top]:
    print(f"merges {merges:3d}  nodes {nodes:4d}  second {second}  {asset}  {graph}")
print("graphs with merge routes:", sum(1 for r in rows if r[0] > 0))
