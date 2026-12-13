import pathlib
import re
import sys

path = pathlib.Path(__file__).with_name("generated_lanes_new.cpp")
text = path.read_text(encoding="utf-8")

tap_loop = re.compile(
    r"\t\tTArray<FVector2D> Branch;\n"
    r"\t\tfor \(int32 Prefix = 0; Prefix <= Knot; \+\+Prefix\)\n"
    r"\t\t\{\n"
    r"\t\t\tBranch.Add\(Knots\[Prefix\].Centre\);\n"
    r"\t\t\}\n"
    r"\t\tif \(PassesUnderNode\(ReaderEdge, Branch\) \|\| EntersSliceBoxes\(.*?\)\)\n"
    r"\t\t\{\n"
    r"\t\t\tcontinue;\n"
    r"\t\t\}\n",
    re.S,
)
new_loop = (
    "\t\tTArray<FVector2D> Branch;\n"
    "\t\tfor (int32 Prefix = 0; Prefix <= Knot; ++Prefix)\n"
    "\t\t{\n"
    "\t\t\tBranch.Add(Knots[Prefix].Centre);\n"
    "\t\t}\n"
    "\t\tif (PassesUnderNode(ReaderEdge, Branch) || EntersBoxes(ReaderEdge, Branch, ReaderForeignBoxes)) { continue; }\n"
)
text, count = tap_loop.subn(new_loop, text)
if count != 1:
    sys.exit(f"tap loop matches: {count}")

replacements = [
    (
        "\t[[nodiscard]]\n\tbool NeedsLane(const FRerouteEdge& Edge) const;\n",
        "\t[[nodiscard]]\n\tbool NeedsLane(const FRerouteEdge& Edge) const;\n"
        "\t[[nodiscard]]\n\tbool EntersBoxes(\n\t\tconst FRerouteEdge& Edge, TConstArrayView<FVector2D> Waypoints, TConstArrayView<FBox2D> Boxes\n\t) const;\n",
    ),
    (
        "bool FGeneratedLanePlanner::StraightWireCrowdsNode(",
        "bool FGeneratedLanePlanner::EntersBoxes(\n"
        "\tconst FRerouteEdge& Edge, const TConstArrayView<FVector2D> Waypoints, const TConstArrayView<FBox2D> Boxes\n"
        ") const\n"
        "{\n"
        "\tif (Boxes.IsEmpty()) { return false; }\n"
        "\tTArray<FVector2D> Logical{ Edge.OutputAnchor };\n"
        "\tLogical.Append(Waypoints.GetData(), Waypoints.Num());\n"
        "\tLogical.Add(Edge.InputAnchor);\n"
        "\treturn EntersSliceBoxes(Logical, Boxes);\n"
        "}\n\n"
        "bool FGeneratedLanePlanner::StraightWireCrowdsNode(",
    ),
    ("\tvoid ReportCounts() const;\n", "\tvoid ReportCounts();\n"),
    ("void FGeneratedLanePlanner::ReportCounts() const\n", "void FGeneratedLanePlanner::ReportCounts()\n"),
]
for old, new in replacements:
    if text.count(old) != 1:
        sys.exit(f"expected one match: {old[:60]!r}")
    text = text.replace(old, new)
path.write_text(text, encoding="utf-8", newline="\n")
print("patched")
