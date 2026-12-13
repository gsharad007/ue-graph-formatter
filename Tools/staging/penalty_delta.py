"""List graphs whose authored readability penalty differs between two scorecard runs.

Usage: penalty_delta.py OLD_RUN NEW_RUN [LIMIT]
"""
import glob
import os
import re
import sys

import same_record

ROOT = same_record.ROOT
AUTHORED = re.compile(r"readability penalty authored ([0-9.]+)")


def authored(run, name):
    result = same_record.normalized(same_record.load(ROOT + run + "/" + name)).get("result", {})
    for line in result.get("diagnostics") or []:
        match = AUTHORED.search(str(line))
        if match:
            return float(match.group(1))
    return None


def main():
    old, new = sys.argv[1], sys.argv[2]
    limit = int(sys.argv[3]) if len(sys.argv) > 3 else 8
    rows = []
    for path in sorted(glob.glob(ROOT + new + "/*.json")):
        name = os.path.basename(path)
        if name == "manifest.json" or not os.path.exists(ROOT + old + "/" + name):
            continue
        a, b = authored(old, name), authored(new, name)
        if a != b:
            rows.append((name, a, b))
    up = sum(1 for _, a, b in rows if a is not None and b is not None and b > a)
    down = sum(1 for _, a, b in rows if a is not None and b is not None and b < a)
    missing = sum(1 for _, a, b in rows if a is None or b is None)
    print(f"changed {len(rows)}: higher {up}, lower {down}, missing on one side {missing}")
    for row in rows[:limit]:
        print("  ", *row)


if __name__ == "__main__":
    main()
