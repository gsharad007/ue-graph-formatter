"""Diagnostics lines that differ between two scorecard runs for one graph file.

Usage: diag_delta.py RUN_A RUN_B GRAPH_FILE
"""
import difflib
import json
import pathlib
import re
import sys

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo")
TIMING = re.compile(r"\d+(\.\d+)?\s*(ms|s)\b")


def lines(run, name):
    record = json.loads((ROOT / run / name).read_text(encoding="utf-8"))
    result = record["result"]
    return [TIMING.sub("T", line) for line in result.get("diagnostics", [])] + ["message: " + result.get("message", "")]


for line in difflib.unified_diff(lines(sys.argv[1], sys.argv[3]), lines(sys.argv[2], sys.argv[3]), lineterm="", n=0):
    print(line[:400])
