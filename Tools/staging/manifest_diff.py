import json
import sys

ROOT = "S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo/"


def load(name):
    with open(ROOT + name + "/manifest.json", encoding="utf-8-sig") as handle:
        return json.load(handle)


def flatten(value, prefix=""):
    if isinstance(value, dict):
        for key, child in value.items():
            yield from flatten(child, prefix + key + ".")
    else:
        yield prefix.rstrip("."), value


old = dict(flatten(load(sys.argv[1])))
new = dict(flatten(load(sys.argv[2])))
for key in sorted(set(old) | set(new)):
    if key.endswith("created"):
        continue
    if old.get(key, "<absent>") != new.get(key, "<absent>"):
        print(key, repr(old.get(key, "<absent>")), "->", repr(new.get(key, "<absent>")))
