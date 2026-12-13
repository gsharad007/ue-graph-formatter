"""Compare two scorecard runs record by record, every field, timings ignored.

Usage: same_record.py RUN_A RUN_B
Ignored: format_seconds, manifest created, node ids (formatter-made comments get a new GUID each run),
diagnostics and message lines that contain a timing.
"""
import glob
import json
import os
import re
import sys

ROOT = "S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo/"
TIMING = re.compile(r"\d+(\.\d+)?\s*(ms|s)\b")
GUID = re.compile(r"[0-9A-F]{32}")
IGNORED_KEYS = {"format_seconds", "created"}


def load(path):
    with open(path, encoding="utf-8-sig") as f:
        return json.load(f)


def named_wires(state):
    names = {n.get("id"): n.get("name") for n in state.get("nodes", [])}
    wires = []
    for wire in state.get("wires", []):
        wire = dict(wire)
        for end in ("from", "to"):
            wire[end] = names.get(wire.get(end), wire.get(end))
        wires.append(wire)
    return {**state, "wires": wires}


def normalized(value):
    if isinstance(value, dict) and "nodes" in value and "wires" in value:
        value = named_wires(value)
    if isinstance(value, dict):
        ignored = IGNORED_KEYS | ({"id"} if "kind" in value else set())
        return {k: normalized(v) for k, v in value.items() if k not in ignored}
    if isinstance(value, list):
        return [normalized(v) for v in value if not (isinstance(v, str) and TIMING.search(v))]
    if isinstance(value, str) and TIMING.search(value):
        return "<timing>"
    if isinstance(value, str):
        return GUID.sub("<guid>", value)
    return value


def differing_keys(ra, rb):
    na, nb = normalized(ra), normalized(rb)
    return sorted(k for k in set(na) | set(nb) if na.get(k) != nb.get(k))


def main():
    a, b = sys.argv[1], sys.argv[2]
    names = sorted(os.path.basename(p) for p in glob.glob(ROOT + b + "/*.json"))
    same = differ = missing = 0
    for name in names:
        path_a = os.path.join(ROOT, a, name)
        if not os.path.exists(path_a):
            missing += 1
            print("missing", name)
            continue
        keys = differing_keys(load(path_a), load(os.path.join(ROOT, b, name)))
        if not keys:
            same += 1
            continue
        differ += 1
        if differ <= 20:
            print("differs", name, keys)
    extra = sorted(set(os.path.basename(p) for p in glob.glob(ROOT + a + "/*.json")) - set(names))
    print("files", len(names), "same", same, "differ", differ, "missing in", a, missing, "only in", a, len(extra))


if __name__ == "__main__":
    main()
