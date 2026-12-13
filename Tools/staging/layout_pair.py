"""List graphs whose final layout ('after') differs between two scorecard runs.

Usage: layout_pair.py RUN_A RUN_B
"""
import sys

from layout_sets import layout_changes

changed = layout_changes(sys.argv[1], sys.argv[2])
for name in changed:
    print(name)
print("layout differs", len(changed))
