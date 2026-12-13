import pathlib
import re
import sys

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source")
names = sys.argv[1:]
files = [p for p in ROOT.rglob("*") if p.suffix in (".cpp", ".h")]
for name in names:
    pattern = re.compile(r"\b" + re.escape(name) + r"\b")
    total = 0
    where = []
    for path in files:
        count = len(pattern.findall(path.read_text(encoding="utf-8", errors="replace")))
        if count:
            total += count
            where.append(f"{path.name}:{count}")
    print(f"{name} {total} {' '.join(where)}")
