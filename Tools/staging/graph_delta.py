"""Per-graph metric changes between two scorecard runs, for the named graph files only.

Usage: graph_delta.py RUN_A RUN_B GRAPH_FILE ...
"""
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "Scorecard"))
import scorecard  # noqa: E402

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo")
KEYS = ("readability_penalty", "wire_through_node", "primary_exec_bent", "crossings_total", "buried_knots",
        "reroute_lane_tight", "wire_length_total", "overlaps")


def metrics_of(run, name):
    record = json.loads((ROOT / run / name).read_text(encoding="utf-8"))
    return scorecard.graph_metrics(record), record["result"].get("diagnostics", [])


for name in sys.argv[3:]:
    old, _ = metrics_of(sys.argv[1], name)
    new, diagnostics = metrics_of(sys.argv[2], name)
    changes = [f"{key} {old.get(key)} -> {new.get(key)}" for key in KEYS if old.get(key) != new.get(key)]
    print(name)
    print("   " + "; ".join(changes or ["no metric change"]))
    for line in diagnostics:
        if "snapped" in line.lower() or "refus" in line.lower():
            print("   diag: " + line[:200])
