"""Shared C++ body scanning: blank out comments and literals, and split a function body into top-level statements."""


def blank(mask, begin, end):
    for i in range(begin, end):
        if mask[i] != "\n":
            mask[i] = " "


def skip_literal(text, index, quote):
    end = index + 1
    while text[end] != quote:
        end += 2 if text[end] == "\\" else 1
    return end


def is_digit_separator(text, index):
    return index > 0 and text[index - 1].isalnum() and text[index - 1] not in "uUL" and index + 1 < len(text) \
        and text[index + 1].isalnum()


def code_mask(text):
    mask = list(text)
    index = 0
    while index < len(text):
        if text.startswith("//", index):
            end = text.find("\n", index)
            end = len(text) if end < 0 else end
            blank(mask, index, end)
            index = end
        elif text.startswith("/*", index):
            end = text.index("*/", index) + 2
            blank(mask, index, end)
            index = end
        elif text.startswith('R"', index) and not (text[index - 1].isalnum() or text[index - 1] == "_"):
            open_paren = text.index("(", index)
            delimiter = text[index + 2:open_paren]
            end = text.index(")" + delimiter + '"', open_paren) + len(delimiter) + 2
            blank(mask, index + 2, end - 1)
            index = end
        elif text[index] == '"':
            end = skip_literal(text, index, '"')
            blank(mask, index + 1, end)
            index = end + 1
        elif text[index] == "'" and not is_digit_separator(text, index):
            end = skip_literal(text, index, "'")
            blank(mask, index + 1, end)
            index = end + 1
        else:
            index += 1
    return "".join(mask)


def body_bounds(mask, text, start_line):
    lines = text.split("\n")
    offset = sum(len(line) + 1 for line in lines[:start_line - 1])
    open_brace = mask.index("{", offset)
    depth = 0
    for index in range(open_brace, len(mask)):
        if mask[index] == "{":
            depth += 1
        elif mask[index] == "}":
            depth -= 1
            if depth == 0:
                return open_brace, index
    raise ValueError("unbalanced body")


def top_level_statements(text, mask, start_line):
    open_brace, close_brace = body_bounds(mask, text, start_line)
    depth = 0
    paren = 0
    statement_start = open_brace + 1
    statements = []
    for index in range(open_brace + 1, close_brace):
        character = mask[index]
        if character == "{":
            depth += 1
        elif character == "}":
            depth -= 1
            if depth == 0 and paren == 0:
                following = mask[index + 1:index + 60].lstrip()
                if not following.startswith((";", ")", ",", "else", "while")):
                    statements.append((statement_start, index + 1))
                    statement_start = index + 1
        elif character == "(":
            paren += 1
        elif character == ")":
            paren -= 1
        elif character == ";" and depth == 0 and paren == 0:
            statements.append((statement_start, index + 1))
            statement_start = index + 1
    return statements
