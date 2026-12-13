import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TARGET = ROOT / "Source/GraphFormatter/Private/K2/K2GraphFormatter.cpp"
BACKUP = pathlib.Path("S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/K2GraphFormatter_before_fallback_split.cpp")
NEW_CODE = pathlib.Path(__file__).with_name("fallback_builder_new.cpp")
START_MARKER = "[[nodiscard]]\nFConservativeFallbackResult BuildConservativeFallback(\n"
END_MARKER = "[[nodiscard]]\nFConservativeFallbackResult BuildConvergedConservativeFallback(\n"


def main():
    raw = TARGET.read_bytes().decode("utf-8")
    if "FConservativeFallbackBuilder" in raw:
        sys.exit("already spliced")
    shutil.copy2(TARGET, BACKUP)
    eol = "\r\n" if "\r\n" in raw else "\n"
    text = raw.replace("\r\n", "\n")
    if text.count(START_MARKER) != 1 or text.count(END_MARKER) != 1:
        sys.exit("markers not unique")
    start = text.index(START_MARKER)
    end = text.index(END_MARKER, start)
    old_body = text[start:end]
    if "TryForwardExecutionShift" not in old_body or "DeferredRerouteRejectionDiagnostic" not in old_body:
        sys.exit("unexpected old body")
    new_code = NEW_CODE.read_text(encoding="utf-8").replace("\r\n", "\n").rstrip("\n") + "\n\n"
    text = text[:start] + new_code + text[end:]
    TARGET.write_bytes(text.replace("\n", eol).encode("utf-8"))
    print(f"spliced: removed {old_body.count(chr(10))} lines, added {new_code.count(chr(10))} lines")


main()
