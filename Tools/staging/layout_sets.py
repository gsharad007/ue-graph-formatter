"""Per switch set, list graphs whose final layout differs between two run prefixes.

Usage: layout_sets.py OLD_PREFIX NEW_PREFIX SET ...
'after' (node positions and wires) is compared; result text is ignored. Graphs that also differ
between NEW_PREFIX_EO and NEW_PREFIX_DOC are counted as bound-event changes.
"""
import glob
import os
import sys

import same_record

ROOT = same_record.ROOT


def after_of(run, name):
    return same_record.normalized(same_record.load(ROOT + run + "/" + name)).get("after")


def layout_changes(old_run, new_run):
    changed = []
    for path in sorted(glob.glob(ROOT + new_run + "/*.json")):
        name = os.path.basename(path)
        if name == "manifest.json" or not os.path.exists(ROOT + old_run + "/" + name):
            continue
        if after_of(old_run, name) != after_of(new_run, name):
            changed.append(name)
    return changed


def main():
    old, new = sys.argv[1], sys.argv[2]
    bound = set(layout_changes(new + "_EO", new + "_DOC"))
    for name in sys.argv[3:]:
        changed = layout_changes(old + "_" + name, new + "_" + name)
        other = [graph for graph in changed if graph not in bound]
        print(f"{name.ljust(7)} layout differs {len(changed)}, bound-event graphs {len(changed) - len(other)}, other {len(other)}")
        for graph in other:
            print("   other:", graph)


if __name__ == "__main__":
    main()
