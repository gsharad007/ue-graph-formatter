"""Replace one function (from its [[nodiscard]] or signature line to its closing brace) with the text of a file.

Usage: splice_function.py TARGET_CPP FUNCTION_LINE REPLACEMENT_FILE
"""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from body_parse import code_mask  # noqa: E402
from extract_stages import function_parts  # noqa: E402

target = pathlib.Path(sys.argv[1])
text = target.read_text(encoding="utf-8")
parts = function_parts(text, code_mask(text), int(sys.argv[2]))
replacement = pathlib.Path(sys.argv[3]).read_text(encoding="utf-8").rstrip("\n")
old_lines = text.count("\n", parts["signature_start"], parts["body_close"] + 1) + 1
target.write_bytes((text[: parts["signature_start"]] + replacement + text[parts["body_close"] + 1:]).encode("utf-8"))
print("replaced", old_lines, "lines with", replacement.count("\n") + 1)
