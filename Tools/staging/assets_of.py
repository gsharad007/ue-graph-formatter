"""Write the asset paths of the named graph files of a scorecard run, one per line.

Usage: assets_of.py RUN OUT_FILE GRAPH_FILE ...
"""
import json
import pathlib
import sys

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo")
run, out, names = sys.argv[1], pathlib.Path(sys.argv[2]), sys.argv[3:]
assets = []
for name in names:
    asset = json.loads((ROOT / run / name).read_text(encoding="utf-8"))["asset"]
    if asset not in assets:
        assets.append(asset)
out.write_text("\n".join(assets) + "\n", encoding="utf-8")
print("\n".join(assets))
