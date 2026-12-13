import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TARGET = ROOT / "Source/GraphFormatter/Private/K2/K2GraphFormatter.cpp"
NEW_CODE = pathlib.Path(__file__).with_name("generated_lanes_new.cpp")

DECLARATION_OLD = "\tEStep PlanRoutedLayout();\n\tEStep StopWhenUnchanged();\n"
DECLARATION_NEW = (
    "\tEStep PlanRoutedLayout();\n"
    "\tEStep StopWhenUnchanged();\n"
)
HELPER_ANCHOR = "\tFBox2D SnapToGrid(FBox2D Box) const;\n"
HELPER_DECLARATIONS = (
    "\tFBox2D SnapToGrid(FBox2D Box) const;\n"
    "\tTArray<FPlannedReroute> PlanGeneratedLanes(const FRerouteSettings& LaneSettings);\n"
    "\tvoid AttachPlannedRoutesToReadabilityEdges();\n"
    "\tvoid MeasureRoutedCandidate();\n"
    "\tvoid ReportRoutedRegressionWithoutRejecting();\n"
    "\tvoid ReportSkippedRouting();\n"
    "\tEStep RejectUnsafeRouting(\n"
    "\t\tconst FReadabilityMetrics& PreRoutingReadability, const FPhysicalWireNodeMetrics& PreRoutingPhysicalWireNodes\n"
    "\t);\n"
)
START_MARKER = "FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlanRoutedLayout()\n{\n"
END_MARKER = "FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::StopWhenUnchanged()\n"


def replace_once(text, old, new):
    count = text.count(old)
    if count != 1:
        sys.exit(f"expected one match, found {count}: {old[:80]!r}")
    return text.replace(old, new)


def main():
    raw = TARGET.read_bytes().decode("utf-8")
    eol = "\r\n" if "\r\n" in raw else "\n"
    text = raw.replace("\r\n", "\n")
    if "FGeneratedLanePlanner" in text:
        sys.exit("already spliced")
    text = replace_once(text, DECLARATION_OLD, DECLARATION_NEW)
    text = replace_once(text, HELPER_ANCHOR, HELPER_DECLARATIONS)
    start = text.index(START_MARKER)
    end = text.index(END_MARKER, start)
    old_body = text[start:end]
    if "PlanSharedLane" not in old_body or "PlanLaneBundle" not in old_body:
        sys.exit("unexpected old body")
    new_code = NEW_CODE.read_text(encoding="utf-8").replace("\r\n", "\n").rstrip("\n") + "\n\n"
    text = text[:start] + new_code + text[end:]
    TARGET.write_bytes(text.replace("\n", eol).encode("utf-8"))
    print(f"spliced: removed {old_body.count(chr(10))} lines, added {new_code.count(chr(10))} lines")


main()
