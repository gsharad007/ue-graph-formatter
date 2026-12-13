"""Print the top-level statements of one function body with their line ranges.

Usage: outline_body.py FILE START_LINE [MIN_LINES]
START_LINE is the line of the function signature. Statements shorter than MIN_LINES (default 1) are folded
into runs. Strings and comments are skipped when matching braces.
"""
import pathlib
import sys


def code_mask(text):
    mask = list(text)
    index = 0
    while index < len(text):
        if text.startswith("//", index):
            end = text.find("\n", index)
            end = len(text) if end < 0 else end
            for i in range(index, end):
                mask[i] = " "
            index = end
        elif text.startswith("/*", index):
            end = text.index("*/", index) + 2
            for i in range(index, end):
                if mask[i] != "\n":
                    mask[i] = " "
            index = end
        elif text[index] == '"':
            end = index + 1
            while text[end] != '"':
                end += 2 if text[end] == "\\" else 1
            for i in range(index + 1, end):
                mask[i] = " "
            index = end + 1
        elif text[index] == "'" and not (index > 0 and text[index - 1].isdigit()):
            end = index + 1
            while text[end] != "'":
                end += 2 if text[end] == "\\" else 1
            for i in range(index + 1, end):
                mask[i] = " "
            index = end + 1
        else:
            index += 1
    return "".join(mask)


def main():
    path = pathlib.Path(sys.argv[1])
    start_line = int(sys.argv[2])
    min_lines = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    text = path.read_text(encoding="utf-8")
    lines = text.split("\n")
    offset = sum(len(line) + 1 for line in lines[:start_line - 1])
    mask = code_mask(text)
    body_start = mask.index("{", offset)
    depth = 0
    paren = 0
    statement_start = None
    statements = []
    index = body_start
    while index < len(mask):
        character = mask[index]
        if character == "{":
            depth += 1
            if depth == 1:
                statement_start = index + 1
        elif character == "}":
            depth -= 1
            if depth == 0:
                break
            if depth == 1 and paren == 0:
                following = mask[index + 1:index + 40].lstrip()
                if not following.startswith((";", ")", ",", "else")):
                    statements.append((statement_start, index + 1))
                    statement_start = index + 1
        elif character == "(":
            paren += 1
        elif character == ")":
            paren -= 1
        elif character == ";" and depth == 1 and paren == 0:
            statements.append((statement_start, index + 1))
            statement_start = index + 1
        index += 1
    run = []
    for begin, end in statements:
        first = text.count("\n", 0, begin + len(text[begin:end]) - len(text[begin:end].lstrip())) + 1
        last = text.count("\n", 0, end) + 1
        head = text[begin:end].strip().split("\n")[0][:110]
        if last - first + 1 < min_lines:
            run.append(first)
            continue
        if run:
            print(f"   {run[0]:6d}-{first - 1:<6d} ({len(run)} short statements)")
            run = []
        print(f"{last - first + 1:5d} {first:6d}-{last:<6d} {head}")
    if run:
        print(f"   {run[0]:6d}-... ({len(run)} short statements)")


main()
