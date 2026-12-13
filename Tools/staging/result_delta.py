"""Show which result fields and diagnostic lines differ for one graph between two scorecard runs.

Usage: result_delta.py RUN_A RUN_B GRAPH_FILE [FIELD]
FIELD defaults to result; second_pass also works.
"""
import difflib
import sys

import same_record

ROOT = same_record.ROOT
field = sys.argv[4] if len(sys.argv) > 4 else "result"
a = same_record.normalized(same_record.load(ROOT + sys.argv[1] + "/" + sys.argv[3])).get(field, {})
b = same_record.normalized(same_record.load(ROOT + sys.argv[2] + "/" + sys.argv[3])).get(field, {})
for key in sorted(set(a) | set(b)):
    if a.get(key) == b.get(key):
        continue
    left, right = a.get(key), b.get(key)
    if isinstance(left, list) and isinstance(right, list):
        lines = [str(x)[:240] for x in left], [str(x)[:240] for x in right]
        print(key)
        for line in difflib.unified_diff(lines[0], lines[1], lineterm="", n=0):
            print("   " + line)
    else:
        print(key, str(left)[:240], "->", str(right)[:240])
