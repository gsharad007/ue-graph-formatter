import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
STAGING = pathlib.Path(__file__).parent
TARGET = ROOT / "Source/GraphFormatter/Private/K2/K2LayoutCore.cpp"
BACKUP = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/K2LayoutCore_before_stacks_split.cpp")

BODY_START = "void FLayoutBuilder::BuildInputStacks()\n{\n"
BODY_END = "FVector2D FLayoutBuilder::LayoutStackNaturally(const int32 NodeIndex)\n"
DECLARATION_OLD = "\tvoid BuildInputStacks();\n"
DECLARATION_NEW = "\tvoid BuildInputStacks();\n\tclass FInputStackBuilder;\n"


def staged(name):
    return (STAGING / name).read_text(encoding="utf-8").replace("\r\n", "\n").strip("\n") + "\n"


def main():
    raw = TARGET.read_bytes().decode("utf-8")
    if "FInputStackBuilder" in raw:
        sys.exit("already spliced")
    shutil.copy2(TARGET, BACKUP)
    eol = "\r\n" if "\r\n" in raw else "\n"
    text = raw.replace("\r\n", "\n")
    if text.count(BODY_START) != 1 or text.count(DECLARATION_OLD) != 1:
        sys.exit("markers not unique")
    start = text.index(BODY_START)
    end = text.index(BODY_END, start)
    if "PureOnly" not in text[start:end]:
        sys.exit("unexpected body")
    new_code = staged("stacks_new.cpp")
    print(f"removed {text[start:end].count(chr(10))}, added {new_code.count(chr(10))}")
    text = text[:start] + new_code + "\n" + text[end:]
    text = text.replace(DECLARATION_OLD, DECLARATION_NEW)
    TARGET.write_bytes(text.replace("\n", eol).encode("utf-8"))
    print("spliced")


main()
