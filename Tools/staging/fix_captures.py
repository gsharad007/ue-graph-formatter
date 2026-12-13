"""Inside FFormatRun, drop member names from lambda capture lists and capture this instead.

Usage: fix_captures.py [--apply]
"""
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from body_parse import code_mask  # noqa: E402

FILE = pathlib.Path(
    "S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source/GraphFormatter/Private/K2/K2GraphFormatter.cpp"
)
CLASS_START = "class FK2GraphFormatter::FFormatRun\n"
REGION_END = "FK2FormatResult FK2GraphFormatter::FormatInternal(const FFormatRequest& Request)"
MEMBER_LINE = re.compile(r"^\t(?!EStep |enum |using |\[\[)[^()\n]*?[\s*&](\w+)\s*(?:\{|;)", re.M)


def member_names(text, class_begin):
    class_end = text.index("\n};\n", class_begin)
    body = text[class_begin:class_end]
    private = body.index("private:")
    names = {match.group(1) for match in MEMBER_LINE.finditer(body[private:])}
    names.add("StyleSettings")
    return names


def matching(mask, open_index):
    depth = 0
    for index in range(open_index, len(mask)):
        if mask[index] == "[":
            depth += 1
        elif mask[index] == "]":
            depth -= 1
            if depth == 0:
                return index
    raise ValueError("unbalanced")


def is_capture_list(mask, index, close):
    before = mask[:index].rstrip()
    if before and (before[-1].isalnum() or before[-1] in "_])["):
        return False
    after = mask[close + 1:close + 40].lstrip()
    return after.startswith(("(", "{", "mutable"))


def rewrite_capture(inner, names):
    entries = [entry.strip() for entry in inner.split(",") if entry.strip()]
    kept = []
    dropped = []
    for entry in entries:
        name = entry.lstrip("&").strip()
        if name in names:
            dropped.append(name)
        else:
            kept.append(entry)
    if not dropped:
        return None, dropped
    if not any(entry in ("this", "&", "=") for entry in kept):
        kept.insert(0, "this")
    return ", ".join(kept), dropped


def main():
    apply = "--apply" in sys.argv
    text = FILE.read_text(encoding="utf-8")
    class_begin = text.index(CLASS_START)
    region_end = text.index(REGION_END)
    names = member_names(text, class_begin)
    mask = code_mask(text)
    pieces = []
    cursor = class_begin
    changes = 0
    index = class_begin
    while True:
        index = mask.find("[", index, region_end)
        if index < 0:
            break
        close = matching(mask, index)
        if is_capture_list(mask, index, close):
            replacement, dropped = rewrite_capture(text[index + 1:close], names)
            if replacement is not None:
                pieces.append(text[cursor:index + 1])
                pieces.append(replacement)
                cursor = close
                changes += 1
                print(f"line {text.count(chr(10), 0, index) + 1}: dropped {dropped}")
        index = close + 1
    pieces.append(text[cursor:])
    print("members:", len(names), "capture lists changed:", changes)
    if apply:
        FILE.write_bytes((text[:class_begin] + "".join(pieces)).encode("utf-8"))
        print("written")


if __name__ == "__main__":
    main()
