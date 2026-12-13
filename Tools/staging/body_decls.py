"""List the top-level declarations of one function body and where later statements use them.

Usage: body_decls.py FILE START_LINE
"""
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from body_parse import code_mask, top_level_statements  # noqa: E402

KEYWORDS = {"if", "for", "while", "return", "do", "switch", "else", "case", "break", "continue", "struct", "class",
            "using", "typedef", "goto", "delete", "new", "throw", "co_return"}
DECLARATION = re.compile(
    r"^(?P<type>(?:const\s+|static\s+|constexpr\s+)*[A-Za-z_][\w:]*(?:<[^;=]*?>)?(?:\s*[*&]+)?(?:\s+const)?(?:\s*[*&]+)?)"
    r"\s+(?P<name>[A-Za-z_]\w*)\s*(?P<tail>=|\{|\(|;|\[)",
    re.S,
)


def declaration_of(masked):
    statement = masked.strip()
    match = DECLARATION.match(statement)
    if not match:
        return None
    first_word = match.group("type").split()[0].split("<")[0]
    if first_word in KEYWORDS or match.group("name") in KEYWORDS:
        return None
    return match.group("type"), match.group("name"), "lambda" if re.search(r"=\s*\[", statement[:400]) else ""


def main():
    path = pathlib.Path(sys.argv[1])
    text = path.read_text(encoding="utf-8")
    mask = code_mask(text)
    statements = top_level_statements(text, mask, int(sys.argv[2]))
    declarations = []
    for index, (begin, end) in enumerate(statements):
        found = declaration_of(mask[begin:end])
        if found:
            declarations.append((index, found))
    line_of = lambda offset: text.count("\n", 0, offset) + 1
    for index, (type_text, name, kind) in declarations:
        word = re.compile(r"(?<![\w.>:])" + re.escape(name) + r"\b")
        users = [i for i in range(index + 1, len(statements)) if word.search(mask[statements[i][0]:statements[i][1]])]
        begin = statements[index][0]
        first = line_of(begin + len(mask[begin:statements[index][1]]) - len(mask[begin:statements[index][1]].lstrip()))
        last_use = line_of(statements[users[-1]][1]) if users else 0
        span = f"{len(users):3d} uses, last L{last_use}" if users else "  unused later"
        print(f"L{first:<6d} {kind:6s} {span:22s} {name:40s} {' '.join(type_text.split())[:60]}")


if __name__ == "__main__":
    main()
