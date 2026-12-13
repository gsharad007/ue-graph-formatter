"""Count rejection reasons in graphs whose layout differs between two scorecard runs.

Usage: reason_delta.py OLD_RUN NEW_RUN
"""
import collections
import re

import layout_sets
import same_record

ROOT = same_record.ROOT
REASON = re.compile(r"because the candidate (creates a [a-z -]+?|makes [a-z ]+?|moves [a-z ]+?)(?: \(|[,.;]| beyond| despite| without)")


def reasons(run, name):
    result = same_record.normalized(same_record.load(ROOT + run + "/" + name)).get("result", {})
    found = collections.Counter()
    for line in result.get("diagnostics") or []:
        for match in REASON.finditer(str(line)):
            found[match.group(1)] += 1
    return found


def main():
    import sys

    old, new = sys.argv[1], sys.argv[2]
    changed = layout_sets.layout_changes(old, new)
    before, after, graphs_more = collections.Counter(), collections.Counter(), collections.Counter()
    for name in changed:
        a, b = reasons(old, name), reasons(new, name)
        before.update(a)
        after.update(b)
        for reason in set(a) | set(b):
            if b[reason] > a[reason]:
                graphs_more[reason] += 1
    print(f"{len(changed)} changed graphs")
    for reason in sorted(set(before) | set(after), key=lambda r: after[r] - before[r], reverse=True):
        print(f"  {reason[:60].ljust(60)} {before[reason]:5d} -> {after[reason]:5d}  graphs with more {graphs_more[reason]}")


if __name__ == "__main__":
    main()
