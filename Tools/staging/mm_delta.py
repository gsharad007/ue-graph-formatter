"""Status transitions and fallback step counts between two scorecard runs.

Usage: mm_delta.py OLD_RUN NEW_RUN
"""
import collections
import glob
import os
import re
import sys

import same_record

ROOT = same_record.ROOT
ZERO = re.compile(r"Conservative refinement 1 proposed \d+ preferred move\(s\), evaluated 0 step")
AUTHORED = re.compile(r"readability penalty authored ([0-9.]+)")


def record(run, name):
    return same_record.normalized(same_record.load(ROOT + run + "/" + name)).get("result", {})


def lines(result):
    return result.get("diagnostics") or []


def has(result, pattern):
    return any(pattern.search(str(line)) for line in lines(result))


def authored(result):
    for line in lines(result):
        match = AUTHORED.search(str(line))
        if match:
            return match.group(1)
    return None


def main():
    old, new = sys.argv[1], sys.argv[2]
    transitions = collections.Counter()
    zero = collections.Counter()
    authored_changed = 0
    examples = collections.defaultdict(list)
    for path in sorted(glob.glob(ROOT + new + "/*.json")):
        name = os.path.basename(path)
        if name == "manifest.json" or not os.path.exists(ROOT + old + "/" + name):
            continue
        a, b = record(old, name), record(new, name)
        key = (a.get("status"), b.get("status"))
        transitions[key] += 1
        zero[(has(a, ZERO), has(b, ZERO))] += 1
        if authored(a) != authored(b):
            authored_changed += 1
        if key[0] != key[1] and len(examples[key]) < 4:
            examples[key].append(name)
    for key, count in transitions.most_common():
        print("status", key, count, examples.get(key, []))
    for key, count in zero.most_common():
        print("zero-steps (old, new)", key, count)
    print("authored penalty changed", authored_changed)


if __name__ == "__main__":
    main()
