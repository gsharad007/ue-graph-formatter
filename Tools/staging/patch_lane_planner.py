import pathlib
import sys

path = pathlib.Path(__file__).with_name("lane_planner_new.cpp")
text = path.read_text(encoding="utf-8")
replacements = [
    (
        "\tif (Request.RowPitch <= 0.0) { return Cells; }\n"
        "\treturn FMath::Max(1, FMath::FloorToInt32(static_cast<double>(Cells) * Cell / RowPitch + ReadabilityEpsilon));\n",
        "\tif (Request.RowPitch > 0.0)\n"
        "\t{\n"
        "\t\treturn FMath::Max(1, FMath::FloorToInt32(static_cast<double>(Cells) * Cell / RowPitch + ReadabilityEpsilon));\n"
        "\t}\n"
        "\treturn Cells;\n",
    ),
    ("\tvoid RecordClimb(const TArray<FVector2D>& Centres) const;\n", "\tvoid RecordClimb(const TArray<FVector2D>& Centres);\n"),
    ("\tvoid AddLane(const TArray<FVector2D>& Centres) const;\n", "\tvoid AddLane(const TArray<FVector2D>& Centres);\n"),
    (
        "void FRerouteLanePlanner::RecordClimb(const TArray<FVector2D>& Centres) const\n",
        "void FRerouteLanePlanner::RecordClimb(const TArray<FVector2D>& Centres)\n",
    ),
    (
        "void FRerouteLanePlanner::AddLane(const TArray<FVector2D>& Centres) const\n",
        "void FRerouteLanePlanner::AddLane(const TArray<FVector2D>& Centres)\n",
    ),
]
for old, new in replacements:
    count = text.count(old)
    if count != 1:
        sys.exit(f"expected one match, found {count}: {old[:60]!r}")
    text = text.replace(old, new)
path.write_text(text, encoding="utf-8", newline="\n")
print("patched")
