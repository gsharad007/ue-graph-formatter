"""Print knot positions and the wires that touch knots, for one graph in two scorecard runs.

Usage: knot_rows.py RUN_A RUN_B GRAPH_FILE
"""
import json
import pathlib
import sys

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo")

for run in sys.argv[1:3]:
    after = json.loads((ROOT / run / sys.argv[3]).read_text(encoding="utf-8"))["after"]
    names = {node["id"]: node["name"] for node in after["nodes"]}
    print(run)
    for node in after["nodes"]:
        if node["kind"] == "knot" or "Knot" in node["name"]:
            print(f"   {node['name']} at ({node['x']},{node['y']})")
    for wire in after["wires"]:
        ends = (names.get(wire["from"], "?"), names.get(wire["to"], "?"))
        if any("Knot" in end for end in ends):
            print(f"   {ends[0]}.{wire['from_pin']} -> {ends[1]}.{wire['to_pin']} points {wire['points']}")
