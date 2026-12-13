"""Count graphs whose second format pass changed anything, per run set.

Usage: second_pass_count.py PREFIX [SET ...]
Reads Saved/Scorecard/touched_3mo/PREFIX_SET/*.json. A second pass counts as changed when its status is not
NoChanges or when it moved nodes, added knots, or removed knots. Missing second-pass data is counted separately.
"""
import collections
import json
import pathlib
import sys

ROOT = pathlib.Path(r"S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo")


def second_pass_state(record):
    second = record.get("second_pass")
    if not isinstance(second, dict):
        return "missing"
    changed = second.get("moved", 0) or second.get("knots", 0) or second.get("removed_knots", 0)
    if changed or second.get("status") not in ("NoChanges",):
        return "changed:" + str(second.get("status"))
    return "stable"


def main():
    prefix = sys.argv[1]
    sets = sys.argv[2:]
    for name in sets:
        folder = ROOT / f"{prefix}_{name}"
        if not folder.is_dir():
            print(f"{prefix}_{name}: missing folder")
            continue
        counts = collections.Counter()
        examples = []
        for path in sorted(folder.glob("*.json")):
            try:
                record = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                counts["unreadable"] += 1
                continue
            state = second_pass_state(record)
            counts[state] += 1
            if state.startswith("changed") and len(examples) < 3:
                examples.append(path.stem)
        print(f"{prefix}_{name}: {dict(sorted(counts.items()))} examples={examples}")


if __name__ == "__main__":
    main()
