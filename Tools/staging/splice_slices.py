import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
STAGING = pathlib.Path(__file__).parent
PRIVATE = ROOT / "Source/GraphFormatter/Private"
BACKUPS = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/before_slices_split")

CORE = PRIVATE / "K2/K2LayoutCore.cpp"
HEADER = PRIVATE / "K2/K2LayoutCore.h"
FORMATTER = PRIVATE / "K2/K2GraphFormatter.cpp"
SPEC = PRIVATE / "Tests/K2DocumentLayout.Spec.cpp"

RECT_END = "struct FRect\n{\n\tdouble Left{ 0.0 };\n\tdouble Top{ 0.0 };\n\tdouble Right{ 0.0 };\n\tdouble Bottom{ 0.0 };\n};\n"
DECLARATION_OLD = "\tvoid SeparateBranchSlices();\n"
DECLARATION_NEW = (
    "\tvoid SeparateBranchSlices();\n"
    "\tclass FBranchSliceSeparator;\n"
    "\t[[nodiscard]]\n"
    "\tFSliceComments CollectSliceComments() const;\n"
)
BODY_START = "void FLayoutBuilder::SeparateBranchSlices()\n{\n"
BODY_END = "TMap<int32, int32> FLayoutBuilder::BuildSliceJoins(const FComponentState& Component) const\n"

FIELD_OLD = "\tint32 BranchSliceFit{ 0 };\n"
FIELD_NEW = "\tEBranchSlicePacking BranchSlicePacking{ EBranchSlicePacking::WholeSlice };\n"
SETTINGS_ANCHOR = "struct FLayoutSettings\n{\n"
ENUM_BLOCK = "enum class EBranchSlicePacking : uint8\n{\n\tWholeSlice,\n\tColumnsAndWires,\n\tColumns,\n};\n\n"

ASSIGN_OLD = "\tLayoutSettings.BranchSliceFit = static_cast<int32>(Style.BranchPathPacking);\n"
ASSIGN_NEW = "\tLayoutSettings.BranchSlicePacking = ToBranchSlicePacking(Style.BranchPathPacking);\n"
HELPER_ANCHOR = "[[nodiscard]]\ndouble ResolveLayoutCellSize(const UFormatterSettings& Settings, const double FineGridSize)\n"
HELPER = (
    "[[nodiscard]]\n"
    "K2Layout::EBranchSlicePacking ToBranchSlicePacking(const EGraphBranchPathPacking Packing)\n"
    "{\n"
    "\tswitch (Packing)\n"
    "\t{\n"
    "\t\tcase EGraphBranchPathPacking::WholePath:\n"
    "\t\t\treturn K2Layout::EBranchSlicePacking::WholeSlice;\n"
    "\t\tcase EGraphBranchPathPacking::ColumnsAndWires:\n"
    "\t\t\treturn K2Layout::EBranchSlicePacking::ColumnsAndWires;\n"
    "\t\tcase EGraphBranchPathPacking::Columns:\n"
    "\t\t\treturn K2Layout::EBranchSlicePacking::Columns;\n"
    "\t}\n"
    "\treturn K2Layout::EBranchSlicePacking::Columns;\n"
    "}\n"
    "\n"
)

SPEC_EDITS = [
    (
        "const auto FitSettings = [](const int32 Fit, const double CommentPadding)",
        "const auto FitSettings = [](const EBranchSlicePacking Fit, const double CommentPadding)",
    ),
    ("Settings.BranchSliceFit = Fit;", "Settings.BranchSlicePacking = Fit;"),
    ("FitSettings(0, 0.0)", "FitSettings(EBranchSlicePacking::WholeSlice, 0.0)"),
]
SPEC_LOOP_OLD = "for (const int32 Fit : { 1, 2 })"
SPEC_LOOP_NEW = "for (const EBranchSlicePacking Fit : { EBranchSlicePacking::ColumnsAndWires, EBranchSlicePacking::Columns })"
SPEC_NAME_OLD = "(mode %d)"
SPEC_NAME_NEW = "(%s)"
SPEC_ARG_OLD = "\t\t\t\t\t   Fit\n\t\t\t\t   ),"
SPEC_ARG_NEW = "\t\t\t\t\t   PackingName(Fit)\n\t\t\t\t   ),"
SPEC_NAME_HELPER_ANCHOR = "\t\t\tconst auto FitSettings = "
SPEC_NAME_HELPER = (
    "\t\t\tconst auto PackingName = [](const EBranchSlicePacking Packing)\n"
    "\t\t\t{ return Packing == EBranchSlicePacking::ColumnsAndWires ? TEXT(\"columns and wires\") : TEXT(\"columns\"); };\n"
)


def staged(name):
    return (STAGING / name).read_text(encoding="utf-8").replace("\r\n", "\n").strip("\n") + "\n"


def replace_count(text, old, new, count):
    found = text.count(old)
    if found != count:
        sys.exit(f"expected {count} match(es), found {found}: {old[:80]!r}")
    return text.replace(old, new)


def replace_range(text, start_marker, end_marker, new_code, required):
    if text.count(start_marker) != 1:
        sys.exit(f"start marker count {text.count(start_marker)}: {start_marker[:60]!r}")
    start = text.index(start_marker)
    end = text.index(end_marker, start)
    old_body = text[start:end]
    if required not in old_body:
        sys.exit(f"unexpected body at {start_marker[:60]!r}")
    print(f"{start_marker.splitlines()[0][:70]}: removed {old_body.count(chr(10))}, added {new_code.count(chr(10))}")
    return text[:start] + new_code + "\n" + text[end:]


def load(path):
    raw = path.read_bytes().decode("utf-8")
    eol = "\r\n" if "\r\n" in raw else "\n"
    return raw.replace("\r\n", "\n"), eol


def save(path, text, eol):
    path.write_bytes(text.replace("\n", eol).encode("utf-8"))


def splice_core():
    text, eol = load(CORE)
    if "FBranchSliceSeparator" in text:
        sys.exit("already spliced")
    text = replace_range(text, BODY_START, BODY_END, staged("slices_body_new.cpp"), "MaxJoinSteps")
    text = replace_count(text, RECT_END, RECT_END + "\n" + staged("slices_types_new.cpp"), 1)
    text = replace_count(text, DECLARATION_OLD, DECLARATION_NEW, 1)
    save(CORE, text, eol)


def splice_header():
    text, eol = load(HEADER)
    text = replace_count(text, FIELD_OLD, FIELD_NEW, 1)
    text = replace_count(text, SETTINGS_ANCHOR, ENUM_BLOCK + SETTINGS_ANCHOR, 1)
    save(HEADER, text, eol)


def splice_formatter():
    text, eol = load(FORMATTER)
    text = replace_count(text, ASSIGN_OLD, ASSIGN_NEW, 1)
    text = replace_count(text, HELPER_ANCHOR, HELPER + HELPER_ANCHOR, 1)
    save(FORMATTER, text, eol)


def splice_spec():
    text, eol = load(SPEC)
    for old, new in SPEC_EDITS:
        text = replace_count(text, old, new, 1)
    text = replace_count(text, SPEC_LOOP_OLD, SPEC_LOOP_NEW, 2)
    text = replace_count(text, SPEC_NAME_OLD, SPEC_NAME_NEW, 2)
    text = replace_count(text, SPEC_ARG_OLD, SPEC_ARG_NEW, 2)
    text = replace_count(text, SPEC_NAME_HELPER_ANCHOR, SPEC_NAME_HELPER + SPEC_NAME_HELPER_ANCHOR, 1)
    save(SPEC, text, eol)


def main():
    BACKUPS.mkdir(parents=True, exist_ok=True)
    for path in (CORE, HEADER, FORMATTER, SPEC):
        shutil.copy2(path, BACKUPS / path.name)
    splice_core()
    splice_header()
    splice_formatter()
    splice_spec()
    print("spliced")


main()
