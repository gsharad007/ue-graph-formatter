"""Print the top-level statements of a function body: line range, size, first line, and declared name.

Usage: outline_function.py FILE FUNCTION_LINE
"""
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from body_decls import declaration_of  # noqa: E402
from body_parse import code_mask  # noqa: E402
from extract_stages import function_parts, line_of, top_level_statements, word_pattern  # noqa: E402

path = pathlib.Path(sys.argv[1])
text = path.read_text(encoding="utf-8")
mask = code_mask(text)
parts = function_parts(text, mask, int(sys.argv[2]))
statements = top_level_statements(text, mask, parts["body_open"], parts["body_close"])
for index, (begin, end) in enumerate(statements):
    code = begin + len(mask[begin:end]) - len(mask[begin:end].lstrip())
    first, last = line_of(text, code), line_of(text, end)
    declaration = declaration_of(mask[begin:end])
    uses = ""
    if declaration:
        pattern = word_pattern(declaration[1])
        later = [line_of(text, b) for b, e in statements[index + 1:] if pattern.search(mask[b:e])]
        uses = f"  [{declaration[1]}: {len(later)} later uses, last L{later[-1] if later else 0}]"
    head = text[code:text.find(chr(10), code)].strip()[:90]
    print(f"{first:6d}-{last:<6d} {last - first + 1:4d}  {head}{uses}")
