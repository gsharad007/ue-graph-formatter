"""Rank lizard duplicate blocks by size; split production code from tests.

Usage: dup_rank.py DUP_SCAN_FILE [MIN_LINES]
A block is a set of file ranges lizard found token-identical. Size is the smallest range length.
"""
import re
import sys

RANGE = re.compile(r"^(Source\\.+?):(\d+) ~ (\d+)$")


def blocks(path):
    current = []
    for line in open(path, encoding="utf-8", errors="replace"):
        line = line.rstrip()
        match = RANGE.match(line)
        if match:
            current.append((match.group(1), int(match.group(2)), int(match.group(3))))
        elif line.startswith("^^^") and current:
            yield current
            current = []


def kind(ranges):
    tests = sum("\\Tests\\" in r[0] for r in ranges)
    if tests == len(ranges):
        return "test"
    return "prod" if tests == 0 else "mixed"


minimum = int(sys.argv[2]) if len(sys.argv) > 2 else 8
ranked = sorted(blocks(sys.argv[1]), key=lambda b: -min(r[2] - r[1] + 1 for r in b))
counts = {"prod": 0, "test": 0, "mixed": 0}
for block in ranked:
    counts[kind(block)] += 1
print("blocks", len(ranked), counts)
for block in ranked:
    size = min(r[2] - r[1] + 1 for r in block)
    if size < minimum or kind(block) == "test":
        continue
    print(f"{kind(block)} {size} lines x{len(block)}")
    for name, first, last in block:
        print(f"   {name.split(chr(92) + 'Private' + chr(92))[-1]}:{first}-{last}")
