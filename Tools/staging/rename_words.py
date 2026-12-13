import pathlib
import re
import sys

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source")
RENAMES = {
    "SubsectionGapCells": "EventGroupGridCells",
    "SubsectionMinGapCells": "EventGroupMinGapCells",
    "BranchSliceGapCells": "BranchPathGapCells",
    "bShiftSubsectionsForDataFlow": "bEventGroupDataFlowShiftsRight",
    "bLifecycleSubsectionOrder": "bLifecycleEventGroupOrder",
    "bAlignSubsectionBounds": "bAlignEventGroupBounds",
    "bRequireFixedPoint": "bRequireStableResult",
    "MaxRerouteKnotsPerWire": "MaxReroutesPerWire",
    "bLaneBranchAtPreviousExit": "bLaneBranchRerouteAtPreviousExit",
    "bCleanUpReroutes": "bReplaceAuthoredReroutes",
    "bStackInputsFromConsumerTop": "bStackInputsBelowReader",
    "bDocumentOrigin": "bStartAtGraphOrigin",
    "LanePitch": "LaneRowSpacing",
    "ParseLanePitch": "ParseLaneRowSpacing",
    "SnappedLanePitch": "SnappedLaneRowSpacing",
    "DataLanePitch": "DataLaneRowSpacing",
}
SKIP = {"GraphFormattingStyleRules.Spec.cpp"}
PATTERN = re.compile(r"\b(" + "|".join(re.escape(name) for name in RENAMES) + r")\b")
mode = sys.argv[1] if len(sys.argv) > 1 else "check"
changed = 0
for path in sorted(p for p in ROOT.rglob("*") if p.suffix in (".cpp", ".h") and p.name not in SKIP):
    raw = path.read_bytes()
    text = raw.decode("utf-8")
    new_text, count = PATTERN.subn(lambda match: RENAMES[match.group(1)], text)
    if count == 0:
        continue
    changed += count
    print(f"{path.relative_to(ROOT)}: {count}")
    if mode == "apply":
        path.write_bytes(new_text.encode("utf-8"))
print("total", changed)
