"""Replace non-ASCII characters in the plugin's authored text files with ASCII equivalents.

Usage: ascii_fix.py [--apply]
Without --apply, prints per-file counts and any character that has no mapping.
Keeps each file's line endings. Drops a UTF-8 BOM once the file is pure ASCII.
"""
import pathlib
import sys

PLUGIN = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter")
PROJECT_STYLE = PLUGIN.parent.parent.parent / ".graph-format"
SKIP_PARTS = {"ThirdParty", "Intermediate", "Binaries", "__pycache__", "node_modules", "package", "staging"}
SUFFIXES = {".cpp", ".h", ".inl", ".cs", ".py", ".md", ".bat", ".ini", ".uplugin", ".txt", ".json", ".graph-format"}

MAPPING = {
    "\u2014": "-", "\u2013": "-", "\u2212": "-", "\u2010": "-", "\u2011": "-",
    "\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"',
    "\u2026": "...", "\u2192": "->", "\u2190": "<-", "\u2194": "<->", "\u21d2": "=>",
    "\u2191": "^", "\u2193": "v",
    "\u00d7": "x", "\u2264": "<=", "\u2265": ">=", "\u2260": "!=", "\u2248": "~", "\u00b1": "+/-",
    "\u00b7": "-", "\u2022": "-", "\u00a0": " ", "\u202f": " ", "\u2009": " ",
    "\u2500": "-", "\u2502": "|", "\u25ba": ">", "\u25b6": ">", "\u25c0": "<",
    "\u250c": "+", "\u2510": "+", "\u2514": "+", "\u2518": "+", "\u251c": "+", "\u2524": "+",
    "\u252c": "+", "\u2534": "+", "\u253c": "+", "\u2550": "=", "\u2551": "|",
    "\u00b2": "^2", "\u00b3": "^3", "\u0394": "d", "\u03a3": "sum ", "\u221e": "inf", "\u2713": "yes", "\u2717": "no",
    "\u00e9": "e", "\u00b0": " deg", "\u2032": "'", "\u00bd": "1/2", "\u2245": "~", "\u2208": "in",
    "\u2192\ufe0f": "->", "\ufe0f": "", "\u2705": "yes", "\u274c": "no", "\u26a0": "WARNING",
}


def authored_files():
    roots = [PLUGIN]
    for root in roots:
        for path in root.rglob("*"):
            relative_parts = set(path.relative_to(PLUGIN).parts)
            if path.is_file() and not SKIP_PARTS & relative_parts and path.suffix in SUFFIXES:
                yield path
    yield PROJECT_STYLE


def ascii_text(text):
    return "".join(MAPPING.get(character, character) for character in text)


def unmapped(text):
    return sorted({c for c in text if ord(c) > 0x7E and c not in MAPPING})


def main():
    apply = "--apply" in sys.argv
    for path in sorted(set(authored_files())):
        data = path.read_bytes()
        has_bom = data.startswith(b"\xef\xbb\xbf")
        text = data[3:].decode("utf-8") if has_bom else data.decode("utf-8")
        count = sum(1 for c in text if ord(c) > 0x7E)
        if not count and not has_bom:
            continue
        fixed = ascii_text(text)
        missing = unmapped(text)
        print(f"{count:6d} bom={int(has_bom)} {path.relative_to(PLUGIN.parent.parent.parent).as_posix()}"
              + (f" UNMAPPED {[f'U+{ord(c):04X}' for c in missing]}" if missing else ""))
        if apply and not missing:
            path.write_bytes(fixed.encode("ascii"))


main()
