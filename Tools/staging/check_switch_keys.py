import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "Source/GraphFormatter/Private"
sys.path.insert(0, str(pathlib.Path(__file__).parent))

text = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in SOURCE.rglob("*.cpp"))
style = (SOURCE / "GraphFormattingStyle.cpp").read_text(encoding="utf-8", errors="replace")
runs = (pathlib.Path(__file__).parent / "switch_runs.py").read_text(encoding="utf-8")
keys = sorted(set(re.findall(r'"(rule\.)?([A-Za-z]+)=', runs)))
missing = 0
for is_rule, key in keys:
    if key in ("assets",):
        continue
    if is_rule:
        found = f'TEXT("{key}")' in style
    else:
        found = f'"GraphFormatter.Experiment.{key}"' in text
    print(("ok      " if found else "MISSING ") + (is_rule or "") + key)
    missing += 0 if found else 1
print("missing", missing)
sys.exit(1 if missing else 0)
