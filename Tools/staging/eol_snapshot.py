"""Record or restore the BOM and line-ending style of every authored C++ file.

Usage: eol_snapshot.py save|check|restore
save writes eol_snapshot.json next to this script. check lists files whose style changed. restore puts the
recorded style back (content is kept; only BOM and line endings change).
"""
import json
import pathlib
import sys

ROOT = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source")
STORE = pathlib.Path(__file__).resolve().parent / "eol_snapshot.json"
BOM = b"\xef\xbb\xbf"


def authored_files():
    for path in sorted(ROOT.rglob("*")):
        if path.suffix in (".cpp", ".h") and "ThirdParty" not in path.parts:
            yield path


def style_of(data):
    crlf = data.count(b"\r\n")
    lf = data.count(b"\n") - crlf
    return {"bom": data.startswith(BOM), "eol": "crlf" if crlf > lf else "lf"}


def normalized(data, style):
    body = data[len(BOM):] if data.startswith(BOM) else data
    body = body.replace(b"\r\n", b"\n")
    if style["eol"] == "crlf":
        body = body.replace(b"\n", b"\r\n")
    return (BOM if style["bom"] else b"") + body


def main():
    command = sys.argv[1]
    if command == "save":
        styles = {path.relative_to(ROOT).as_posix(): style_of(path.read_bytes()) for path in authored_files()}
        STORE.write_text(json.dumps(styles, indent=1), encoding="ascii")
        print("saved", len(styles))
        return
    styles = json.loads(STORE.read_text(encoding="ascii"))
    changed = 0
    for path in authored_files():
        key = path.relative_to(ROOT).as_posix()
        if key not in styles:
            print("new file", key, style_of(path.read_bytes()))
            continue
        data = path.read_bytes()
        fixed = normalized(data, styles[key])
        if fixed != data:
            changed += 1
            print("style changed", key, style_of(data), "->", styles[key])
            if command == "restore":
                path.write_bytes(fixed)
    print("changed", changed)


main()
