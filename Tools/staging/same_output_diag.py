"""Compare node geometry, second-pass status and result diagnostics of two scorecard runs.

Usage: same_output_diag.py RUN_A RUN_B
Diagnostics lines with timings are ignored.
"""
import glob
import json
import os
import re
import sys

ROOT = "S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo/"
TIMING = re.compile(r"\d+(\.\d+)?\s*(ms|s)\b")


def load(path):
    with open(path, encoding="utf-8-sig") as f:
        return json.load(f)


def geometry(state):
    return sorted((n["name"], n["x"], n["y"], n["w"], n["h"]) for n in state["nodes"])


def diagnostics(run):
    return [line for line in run.get("result", {}).get("diagnostics", []) if not TIMING.search(line)]


def differences(ra, rb):
    keys = [k for k in ("before", "after", "edited") if k in ra or k in rb]
    diffs = [k for k in keys if k not in ra or k not in rb or geometry(ra[k]) != geometry(rb[k])]
    if ra.get("second_pass", {}).get("status") != rb.get("second_pass", {}).get("status"):
        diffs.append("second_pass")
    if diagnostics(ra) != diagnostics(rb):
        diffs.append("diagnostics")
    return diffs


def first_diagnostic_difference(ra, rb):
    da, db = diagnostics(ra), diagnostics(rb)
    for index in range(max(len(da), len(db))):
        left = da[index] if index < len(da) else "<none>"
        right = db[index] if index < len(db) else "<none>"
        if left != right:
            return f"      a: {left[:220]}\n      b: {right[:220]}"
    return ""


def main():
    a, b = sys.argv[1], sys.argv[2]
    names = [os.path.basename(p) for p in glob.glob(ROOT + b + "/*.json") if not p.endswith("manifest.json")]
    same = differ = missing = 0
    shown = 0
    for name in sorted(names):
        path_a = os.path.join(ROOT, a, name)
        if not os.path.exists(path_a):
            missing += 1
            continue
        ra, rb = load(path_a), load(os.path.join(ROOT, b, name))
        diffs = differences(ra, rb)
        if not diffs:
            same += 1
            continue
        differ += 1
        print("differs", name, diffs)
        if "diagnostics" in diffs and shown < 10:
            shown += 1
            print(first_diagnostic_difference(ra, rb))
    print("graphs", len(names), "same", same, "differ", differ, "missing in", a, missing)


if __name__ == "__main__":
    main()
