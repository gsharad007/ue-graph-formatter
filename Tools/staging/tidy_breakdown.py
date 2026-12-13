"""Count plugin clang-tidy warnings in one tidy_clone log by file, by check, and within line ranges.

Usage: tidy_breakdown.py LOG [FILE:FIRST-LAST ...]
"""
import collections
import pathlib
import re
import sys

FINDING = re.compile(r"^(.*?):(\d+):\d+: warning: (.*)\[([^\]]+)\]$")
MARK = "GraphFormatter/Source/"

log = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8", errors="replace").splitlines()
seen = set()
by_file, by_check, ranged = collections.Counter(), collections.Counter(), collections.Counter()
ranges = []
for spec in sys.argv[2:]:
    name, span = spec.rsplit(":", 1)
    first, last = span.split("-")
    ranges.append((spec, name, int(first), int(last)))
for line in log:
    match = FINDING.match(line.rstrip())
    if not match:
        continue
    path, row, message, check = match.groups()
    path = path.replace("\\", "/")
    if MARK not in path:
        continue
    key = (path, row, check, message)
    if key in seen:
        continue
    seen.add(key)
    short = path.split(MARK)[-1]
    by_file[short] += 1
    by_check[check] += 1
    for spec, name, first, last in ranges:
        if short.endswith(name) and first <= int(row) <= last:
            ranged[(spec, check)] += 1
print("unique plugin warnings", len(seen))
for name, count in by_file.most_common(8):
    print("  file", count, name)
for check, count in by_check.most_common(8):
    print("  check", count, check)
for (spec, check), count in sorted(ranged.items()):
    print("  range", spec, count, check)
