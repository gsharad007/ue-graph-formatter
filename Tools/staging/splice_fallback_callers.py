import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
STAGING = pathlib.Path(__file__).parent
TARGET = ROOT / "Source/GraphFormatter/Private/K2/K2GraphFormatter.cpp"
BACKUP = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/K2GraphFormatter_before_fallback_callers.cpp")

CONVERGED_START = "[[nodiscard]]\nFConservativeFallbackResult BuildConvergedConservativeFallback(\n"
CONVERGED_END = "[[nodiscard]]\nFBox2D ResolveCurrentNodeBounds(const UEdGraphNode& Node, const FGraphGeometrySnapshot& Geometry)\n"
GUARD_ANCHOR = "[[nodiscard]]\nFBox2D InflateBox(const FBox2D& Bounds, const double Amount)\n{ return Bounds.ExpandBy(FMath::Max(0.0, Amount)); }\n"
TRY_START = "FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::TryConservativeFallback()\n{\n"
TRY_END = "FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RejectUnsafeLayout()\n"
DECLARATION_ANCHOR = "\tFBox2D SnapToGrid(FBox2D Box) const;\n"
DECLARATIONS = (
    "\tFBox2D SnapToGrid(FBox2D Box) const;\n"
    "\tTOptional<TMap<UEdGraphNode*, FVector2D>> RebuildFallbackPreferredPositions(\n"
    "\t\tconst TMap<UEdGraphNode*, FVector2D>& AcceptedPositions\n"
    "\t) const;\n"
    "\tTOptional<K2Layout::FGraphSnapshot> SnapshotAtPositions(const TMap<UEdGraphNode*, FVector2D>& Positions) const;\n"
    "\tTOptional<TMap<UEdGraphNode*, FVector2D>> PreferredPositionsFromPlan(\n"
    "\t\tconst K2Layout::FLayoutPlan& Plan, const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions\n"
    "\t) const;\n"
    "\tFFallbackCommentInputs MakeFallbackCommentInputs() const;\n"
    "\tTArray<FFallbackComment> CollectFallbackComments() const;\n"
    "\tTSet<const UEdGraphNode*> CollectFallbackCommentMembers(const UEdGraphNode_Comment& Comment) const;\n"
    "\tFString FindFallbackPhysicalRegression(\n"
    "\t\tconst FFallbackShapeLimits& ShapeLimits,\n"
    "\t\tconst FFallbackCommentGuard& CommentGuard,\n"
    "\t\tconst TMap<UEdGraphNode*, FVector2D>& Positions\n"
    "\t) const;\n"
    "\tbool IsFallbackAdmissible(const FConservativeFallbackResult& Fallback) const;\n"
    "\tbool NeedsFallbackPhysicalCheck(const FConservativeFallbackResult& Fallback) const;\n"
    "\tvoid ApplyConservativeFallback(const FConservativeFallbackResult& Fallback);\n"
    "\tvoid AdoptConservativeFallback(\n"
    "\t\tconst FConservativeFallbackResult& Fallback, FPhysicalWireNodeMetrics FallbackPhysicalWireNodes\n"
    "\t);\n"
    "\tvoid ReportAdoptedFallback(const FConservativeFallbackResult& Fallback);\n"
    "\tvoid ReportRejectedFallback(const FConservativeFallbackResult& Fallback, const FString& FallbackPhysicalRegression);\n"
)
SNAP_OLD = (
    "FBox2D FK2GraphFormatter::FFormatRun::SnapToGrid(FBox2D Box) const\n"
    "{\n"
    "\tBox.Min.X = FMath::FloorToDouble(Box.Min.X / GridSize) * GridSize;\n"
    "\tBox.Min.Y = FMath::FloorToDouble(Box.Min.Y / GridSize) * GridSize;\n"
    "\tBox.Max.X = FMath::CeilToDouble(Box.Max.X / GridSize) * GridSize;\n"
    "\tBox.Max.Y = FMath::CeilToDouble(Box.Max.Y / GridSize) * GridSize;\n"
    "\treturn Box;\n"
    "}\n"
)
SNAP_NEW = "FBox2D FK2GraphFormatter::FFormatRun::SnapToGrid(const FBox2D Box) const\n{ return SnapBoxToGrid(Box, GridSize); }\n"


def staged(name):
    return (STAGING / name).read_text(encoding="utf-8").replace("\r\n", "\n").strip("\n") + "\n"


def replace_once(text, old, new):
    if text.count(old) != 1:
        sys.exit(f"expected one match, found {text.count(old)}: {old[:80]!r}")
    return text.replace(old, new)


def replace_range(text, start_marker, end_marker, new_code, required):
    if text.count(start_marker) != 1:
        sys.exit(f"start marker count {text.count(start_marker)}: {start_marker[:60]!r}")
    start = text.index(start_marker)
    end = text.index(end_marker, start)
    old_body = text[start:end]
    if required not in old_body:
        sys.exit(f"unexpected body at {start_marker[:60]!r}")
    print(f"{start_marker.splitlines()[-1][:70]}: removed {old_body.count(chr(10))}, added {new_code.count(chr(10))}")
    return text[:start] + new_code + "\n" + text[end:]


def main():
    raw = TARGET.read_bytes().decode("utf-8")
    if "FConvergedFallbackBuilder" in raw:
        sys.exit("already spliced")
    shutil.copy2(TARGET, BACKUP)
    eol = "\r\n" if "\r\n" in raw else "\n"
    text = raw.replace("\r\n", "\n")
    text = replace_range(text, TRY_START, TRY_END, staged("try_fallback_new.cpp"), "FindCommentViolation")
    text = replace_once(text, DECLARATION_ANCHOR, DECLARATIONS)
    text = replace_once(text, SNAP_OLD, SNAP_NEW)
    text = replace_once(text, GUARD_ANCHOR, GUARD_ANCHOR + "\n" + staged("comment_guard_new.cpp"))
    text = replace_range(text, CONVERGED_START, CONVERGED_END, staged("converged_fallback_new.cpp"), "RefinementPassCount")
    TARGET.write_bytes(text.replace("\n", eol).encode("utf-8"))
    print("spliced")


main()
