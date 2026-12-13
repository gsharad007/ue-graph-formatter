"""Remove source comments that the comment rule does not allow, and archive their text.

Usage: strip_comments.py [--apply] [--show-kept]
Kept: the file's leading legal notice, HACK:/WORKAROUND:/WHY: lines, lines with an http(s) reference,
clang-format and NOLINT directives, and the "// namespace" closers clang-format writes.
The removed text goes to Docs/SOURCE_COMMENTS_ARCHIVE.md, grouped by file and function.
"""
import pathlib
import re
import sys

sys.path.insert(0, "S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness/_pydeps")
import lizard  # noqa: E402

PLUGIN = pathlib.Path("S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter")
SOURCE = PLUGIN / "Source"
ARCHIVE = PLUGIN / "Docs" / "SOURCE_COMMENTS_ARCHIVE.md"
KEPT_PREFIXES = ("HACK:", "WORKAROUND:", "WHY:")
DIRECTIVES = re.compile(r"^(clang-format (off|on)|NOLINT|namespace\b)")


def is_digit_separator(text, index):
    start = index
    while start > 0 and (text[start - 1].isalnum() or text[start - 1] == "'"):
        start -= 1
    return start < index and text[start].isdigit() and index + 1 < len(text) and text[index + 1].isalnum()


def skip_quoted(text, index, quote):
    index += 1
    while index < len(text) and text[index] != quote:
        index += 2 if text[index] == "\\" else 1
    return index + 1


def skip_raw_string(text, index):
    open_paren = text.index("(", index)
    delimiter = text[index + 2:open_paren]
    return text.index(")" + delimiter + '"', open_paren) + len(delimiter) + 2


def is_raw_string_start(text, index):
    return text.startswith('R"', index) and (index == 0 or not (text[index - 1].isalnum() or text[index - 1] == "_"))


def find_comments(text):
    comments = []
    index = 0
    while index < len(text):
        if is_raw_string_start(text, index):
            index = skip_raw_string(text, index)
        elif text[index] == '"':
            index = skip_quoted(text, index, '"')
        elif text[index] == "'" and not is_digit_separator(text, index):
            index = skip_quoted(text, index, "'")
        elif text.startswith("//", index):
            end = text.find("\n", index)
            end = len(text) if end < 0 else end
            if text[end - 1:end] == "\r":
                end -= 1
            comments.append((index, end))
            index = end
        elif text.startswith("/*", index):
            end = text.index("*/", index + 2) + 2
            comments.append((index, end))
            index = end
        else:
            index += 1
    return comments


def comment_body(raw):
    lines = []
    for line in raw.splitlines():
        stripped = line.strip()
        for prefix in ("///", "//!", "//", "/**", "/*!", "/*", "*/", "*"):
            if stripped.startswith(prefix):
                stripped = stripped[len(prefix):]
                break
        stripped = stripped.removesuffix("*/").strip()
        if stripped and not set(stripped) <= set("-=*/~ "):
            lines.append(stripped)
    return lines


def first_code_offset(text, comments):
    index = 0
    for start, end in comments:
        if text[index:start].strip():
            return index
        index = end
    return index


def is_kept(text, start, end, legal_limit):
    body = comment_body(text[start:end])
    joined = " ".join(body)
    if start < legal_limit and re.search(r"(?i)copyright|license", joined):
        return True
    if not body:
        return False
    if body[0].startswith(KEPT_PREFIXES) or DIRECTIVES.match(body[0]):
        return True
    return "http://" in joined or "https://" in joined


def line_bounds(text, start, end):
    line_start = text.rfind("\n", 0, start) + 1
    line_end = text.find("\n", end)
    line_end = len(text) if line_end < 0 else line_end + 1
    return line_start, line_end


def removal_span(text, start, end):
    line_start, line_end = line_bounds(text, start, end)
    before = text[line_start:start]
    after = text[end:line_end]
    if not before.strip() and not after.strip():
        return line_start, line_end, "line"
    if not after.strip():
        return line_start + len(before.rstrip()), end, "trailing"
    return start, end, "inline"


def is_whole_line(text, start, end):
    return removal_span(text, start, end)[2] == "line"


def tidy_blank_lines(text, sites):
    lines = text.split("\n")
    drop = set()
    for site in sites:
        previous_index = site - 1
        next_index = site
        if previous_index < 0 or next_index >= len(lines):
            continue
        previous_line = lines[previous_index].strip()
        next_line = lines[next_index].strip()
        if not previous_line and not next_line:
            drop.add(next_index)
        elif previous_line.endswith("{") and not next_line:
            drop.add(next_index)
        elif not previous_line and next_line.startswith("}"):
            drop.add(previous_index)
    return "\n".join(line for index, line in enumerate(lines) if index not in drop)


def enclosing_function(functions, line):
    for function in functions:
        if function.start_line <= line <= function.end_line:
            return function.name
    return "(file scope)"


def strip_file(path):
    data = path.read_bytes()
    text = data.decode("utf-8")
    comments = find_comments(text)
    legal_limit = first_code_offset(text, comments)
    functions = lizard.analyze_file.analyze_source_code(str(path), text).function_list
    removed = []
    kept = []
    pieces = []
    cursor = 0
    sites = []
    output_line = 0
    previous_kept_line = None
    for start, end in comments:
        line = text.count("\n", 0, start) + 1
        continuation = previous_kept_line == line - 1 and is_whole_line(text, start, end)
        if continuation or is_kept(text, start, end, legal_limit):
            kept.append((line, text[start:end]))
            previous_kept_line = line + text.count("\n", start, end)
            continue
        previous_kept_line = None
        span_start, span_end, kind = removal_span(text, start, end)
        if span_start < cursor:
            continue
        removed.append((line, enclosing_function(functions, line), comment_body(text[start:end])))
        piece = text[cursor:span_start]
        pieces.append(piece)
        output_line += piece.count("\n")
        if kind == "line":
            sites.append(output_line)
        cursor = span_end
    pieces.append(text[cursor:])
    stripped = tidy_blank_lines("".join(pieces), sites)
    return stripped, removed, kept


def authored_sources():
    for path in sorted(SOURCE.rglob("*")):
        if path.suffix in (".cpp", ".h", ".cs", ".inl") and "ThirdParty" not in path.parts:
            yield path


def archive_section(path, removed):
    lines = [f"## {path.relative_to(PLUGIN).as_posix()}", ""]
    current = None
    for line, function, body in removed:
        if not body:
            continue
        if function != current:
            lines += [f"- {function}"]
            current = function
        lines += [f"  - L{line}: " + " ".join(body)]
    return lines + [""]


def main():
    apply = "--apply" in sys.argv
    show_kept = "--show-kept" in sys.argv
    archive = ["# Source comments archive", "",
               "Comments removed from the plugin source under the comment rule, with the function they sat in.",
               "Line numbers refer to the source before removal.", ""]
    total_removed = 0
    for path in authored_sources():
        stripped, removed, kept = strip_file(path)
        total_removed += len(removed)
        if show_kept:
            for line, raw in kept:
                if "Copyright" not in raw and not raw.lstrip("/ ").startswith("namespace"):
                    print(f"KEPT {path.name}:{line}: {raw[:160]!r}")
        if removed:
            print(f"{len(removed):5d} {path.relative_to(SOURCE).as_posix()}")
            archive += archive_section(path, removed)
        if apply and removed:
            path.write_bytes(stripped.encode("utf-8"))
    print("comments removed:", total_removed)
    if apply:
        ARCHIVE.write_bytes("\n".join(archive).encode("ascii", errors="replace"))


main()
