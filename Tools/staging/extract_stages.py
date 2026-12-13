"""Turn one large free function into a file-local method object: one member function per stage.

Usage: extract_stages.py SPEC.json [--apply]
SPEC keys:
  file          C++ file
  function_line line holding the function name
  class         name of the generated class
  stages        [[StageName, first_line], ...] in body order; the first stage starts at the first statement
  lambdas       {LambdaName: "member function signature"} for lambdas used by more than one stage
  members       optional {Name: "member declaration"} to override a generated member declaration
Declarations read by a later stage or by a promoted lambda become members; the rest stay local.
Without --apply, prints the stage sizes, members and converted returns.
"""
import json
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from body_decls import declaration_of  # noqa: E402
from body_parse import code_mask  # noqa: E402


def line_of(text, offset):
    return text.count("\n", 0, offset) + 1


def offset_of_line(text, line):
    return sum(len(part) + 1 for part in text.split("\n")[: line - 1])


def matching(mask, open_index, opener, closer):
    depth = 0
    for index in range(open_index, len(mask)):
        if mask[index] == opener:
            depth += 1
        elif mask[index] == closer:
            depth -= 1
            if depth == 0:
                return index
    raise ValueError("unbalanced")


def split_top_level(text, mask, separator):
    parts, depth, start = [], 0, 0
    for index, character in enumerate(mask):
        if character in "(<[{":
            depth += 1
        elif character in ")>]}":
            depth -= 1
        elif character == separator and depth == 0:
            parts.append(text[start:index])
            start = index + 1
    parts.append(text[start:])
    return [part.strip() for part in parts if part.strip()]


def parse_parameters(text):
    mask = code_mask(text)
    parameters = []
    for part in split_top_level(text, mask, ","):
        part_mask = code_mask(part)
        default = None
        equals = [i for i, c in enumerate(part_mask) if c == "=" and part_mask[i - 1] not in "=!<>"
                  and (i + 1 >= len(part_mask) or part_mask[i + 1] != "=")]
        if equals:
            default = part[equals[0] + 1:].strip()
            part = part[: equals[0]].strip()
        name = re.search(r"(\w+)\s*$", part).group(1)
        kind = part[: -len(name)].strip()
        parameters.append({"type": kind, "name": name, "default": default})
    return parameters


def member_type_of_parameter(kind):
    words = " ".join(kind.split())
    if "&" in words or "*" in words:
        return words
    return words if words.startswith("const ") else words


def function_parts(text, mask, function_line):
    start = offset_of_line(text, function_line)
    open_paren = mask.index("(", start)
    close_paren = matching(mask, open_paren, "(", ")")
    body_open = mask.index("{", close_paren)
    body_close = matching(mask, body_open, "{", "}")
    header = text[start:open_paren]
    signature_start = start
    attribute = text.rfind("[[nodiscard]]", 0, start)
    if attribute >= 0 and text[attribute:start].strip() == "[[nodiscard]]":
        signature_start = attribute
    return {
        "signature_start": signature_start,
        "header": header.strip(),
        "parameters_text": text[open_paren + 1:close_paren],
        "signature_text": text[signature_start:body_open],
        "body_open": body_open,
        "body_close": body_close,
    }


def top_level_statements(text, mask, body_open, body_close):
    depth = paren = 0
    statement_start = body_open + 1
    statements = []
    for index in range(body_open + 1, body_close):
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


def is_lambda_brace(mask, index):
    before = mask[:index].rstrip()
    if before.endswith("]"):
        return True
    for suffix in ("mutable", "noexcept"):
        if before.endswith(suffix):
            before = before[: -len(suffix)].rstrip()
    arrow = re.search(r"->\s*[\w:<>,*&\s]+$", before)
    if arrow:
        before = before[: arrow.start()].rstrip()
    if not before.endswith(")"):
        return False
    depth = 0
    for position in range(len(before) - 1, -1, -1):
        if before[position] == ")":
            depth += 1
        elif before[position] == "(":
            depth -= 1
            if depth == 0:
                return before[:position].rstrip().endswith("]")
    return False


def stage_returns(mask):
    returns, stack = [], []
    for match in re.finditer(r"[{}]|\breturn\b", mask):
        token = match.group(0)
        if token == "{":
            stack.append(is_lambda_brace(mask, match.start()))
        elif token == "}":
            stack.pop()
        elif not any(stack):
            end = mask.index(";", match.start())
            while mask[match.start():end + 1].count("(") != mask[match.start():end + 1].count(")"):
                end = mask.index(";", end + 1)
            returns.append((match.start(), end + 1))
    return returns


def rewrite_returns(body, member_names):
    mask = code_mask(body)
    pieces, cursor, converted = [], 0, []
    for begin, end in stage_returns(mask):
        expression = body[begin + len("return"):end - 1].strip()
        line_start = body.rfind("\n", 0, begin) + 1
        indent = re.match(r"[ \t]*", body[line_start:begin]).group(0)
        if not expression:
            replacement = "return EStep::Finished;"
        else:
            value = f"MoveTemp({expression})" if expression in member_names else expression
            replacement = f"Output = {value};\n{indent}return EStep::Finished;"
        converted.append(expression.split("\n")[0][:50])
        pieces += [body[cursor:begin], replacement]
        cursor = end
    pieces.append(body[cursor:])
    return "".join(pieces), converted


def lambda_body(text, mask, begin):
    capture = mask.index("[", mask.index("=", begin))
    close_capture = matching(mask, capture, "[", "]")
    open_paren = mask.index("(", close_capture)
    close_paren = matching(mask, open_paren, "(", ")")
    open_brace = mask.index("{", close_paren)
    close_brace = matching(mask, open_brace, "{", "}")
    return text[open_brace + 1:close_brace]


def dedent(block):
    return "\n".join(line[1:] if line.startswith("\t") else line for line in block.split("\n"))


def member_type(type_text):
    words = " ".join(type_text.split())
    if words.startswith("constexpr ") or words.startswith("static ") or "&" in words or words == "auto":
        return None
    if words.endswith("* const"):
        words = words[: -len(" const")]
    if words.startswith("const ") and "*" not in words:
        words = words[len("const "):]
    return words


def rewrite_declaration(statement, type_text, name):
    stripped = statement.strip()
    match = re.match(r"(?s)^.*?\b" + re.escape(name) + r"\s*(?P<tail>=|\{|\(|;)", stripped)
    tail = match.group("tail")
    rest = stripped[match.end("tail") - 1:]
    if tail == ";":
        return ""
    if tail == "=":
        return f"{name} {rest}"
    return f"{name} = {member_type(type_text)}{rest}"


def word_pattern(name):
    return re.compile(r"(?<![\w.>:])" + re.escape(name) + r"\b")


def is_capture_list(mask, index, close):
    before = mask[:index].rstrip()
    if before and (before[-1].isalnum() or before[-1] in "_])["):
        return False
    return mask[close + 1:close + 40].lstrip().startswith(("(", "{", "mutable"))


def rewrite_captures(text, names):
    mask = code_mask(text)
    pieces, cursor, index = [], 0, 0
    while True:
        index = mask.find("[", index)
        if index < 0:
            break
        close = matching(mask, index, "[", "]")
        if is_capture_list(mask, index, close):
            entries = [entry.strip() for entry in text[index + 1:close].split(",") if entry.strip()]
            kept = [entry for entry in entries if entry.lstrip("&").strip() not in names]
            if len(kept) != len(entries):
                if not any(entry in ("this", "&", "=") for entry in kept):
                    kept.insert(0, "this")
                pieces += [text[cursor:index + 1], ", ".join(kept)]
                cursor = close
        index = close + 1
    pieces.append(text[cursor:])
    return "".join(pieces)


def qualify_signature(signature, class_name):
    name_match = re.search(r"(\w+)\s*\(", signature)
    return signature[: name_match.start(1)] + f"{class_name}::" + signature[name_match.start(1):]


def build(spec):
    path = pathlib.Path(spec["file"])
    text = path.read_text(encoding="utf-8")
    mask = code_mask(text)
    parts = function_parts(text, mask, spec["function_line"])
    return_type = re.sub(r"\s*\w+$", "", parts["header"]).strip()
    returns_void = return_type == "void"
    parameters = parse_parameters(parts["parameters_text"])
    statements = top_level_statements(text, mask, parts["body_open"], parts["body_close"])
    stage_lines = [line for _, line in spec["stages"]]
    lambdas = spec.get("lambdas", {})

    records = []
    for begin, end in statements:
        code = begin + len(mask[begin:end]) - len(mask[begin:end].lstrip())
        first_line = line_of(text, code)
        stage = max(i for i, line in enumerate(stage_lines) if line <= first_line) if first_line >= stage_lines[0] else 0
        declaration = declaration_of(mask[begin:end])
        name = declaration[1] if declaration else None
        kind = "lambda" if declaration and name in lambdas else "declaration" if declaration else "statement"
        records.append({"begin": text.rfind("\n", 0, code) + 1, "end": end, "stage": stage, "kind": kind,
                        "name": name, "type": declaration[0] if declaration else None})

    units = {}
    for record in records:
        unit = ("lambda", record["name"]) if record["kind"] == "lambda" else ("stage", record["stage"])
        units.setdefault(unit, []).append(mask[record["begin"]:record["end"]])
    unit_text = {unit: "\n".join(body) for unit, body in units.items()}

    overrides = spec.get("members", {})
    members = []
    for record in records:
        if record["kind"] != "declaration":
            continue
        own = ("stage", record["stage"])
        pattern = word_pattern(record["name"])
        used_elsewhere = any(pattern.search(body) for unit, body in unit_text.items() if unit != own)
        record["member"] = used_elsewhere or record["name"] in overrides
        if record["member"]:
            members.append(record)
    member_names = {record["name"] for record in members} | {p["name"] for p in parameters}
    seen = set()
    problems = []
    for name in [record["name"] for record in members] + [p["name"] for p in parameters]:
        if name in seen:
            problems.append(f"two declarations share the member name {name}")
        seen.add(name)

    stage_bodies = {index: [] for index in range(len(spec["stages"]))}
    lambda_definitions = {}
    for record in records:
        statement = text[record["begin"]:record["end"]]
        if record["kind"] == "lambda":
            lambda_definitions[record["name"]] = dedent(lambda_body(text, mask, record["begin"]))
            continue
        if record["kind"] == "declaration" and record["member"]:
            indent = statement[: len(statement) - len(statement.lstrip())]
            if member_type(record["type"]) is None and record["name"] not in overrides:
                problems.append(f"needs a member override: {record['name']} ({' '.join(record['type'].split())})")
                continue
            rewritten = rewrite_declaration(statement, record["type"], record["name"])
            statement = f"{indent}{rewritten}" if rewritten else ""
        if statement:
            stage_bodies[record["stage"]].append(statement)

    member_lines = []
    for record in members:
        if record["name"] in overrides:
            member_lines.append("\t" + overrides[record["name"]])
        elif member_type(record["type"]) is not None:
            member_lines.append(f"\t{member_type(record['type'])} {record['name']}{{}};")

    stage_definitions, report = [], []
    for index, (name, _) in enumerate(spec["stages"]):
        body = "\n" + "\n".join(statement.rstrip() for statement in stage_bodies[index])
        body, converted = rewrite_returns(body, member_names)
        report.append(f"{name}: {body.count(chr(10)) + 1} lines, returns {converted}")
        tail = "" if body.rstrip().endswith("return EStep::Finished;") else "\n\treturn EStep::Continue;"
        stage_definitions.append(f"{spec['class']}::EStep {spec['class']}::{name}()\n{{{body}{tail}\n}}\n")

    lambda_texts = []
    for name, signature in lambdas.items():
        lambda_texts.append(f"{qualify_signature(signature, spec['class'])}\n{{{lambda_definitions[name]}}}\n")

    class_name = spec["class"]
    constructor_parameters = ", ".join(f"{p['type']} In{p['name']}" for p in parameters)
    initializers = "\n".join(f"\t{', ' if i else ': '}{p['name']}(In{p['name']})" for i, p in enumerate(parameters))
    parameter_members = "\n".join(f"\t{member_type_of_parameter(p['type'])} {p['name']};" for p in parameters)
    output_member = "" if returns_void else f"\t{return_type} Output{{}};\n"
    steps = "\n".join(f"\t\t&{class_name}::{name}," for name, _ in spec["stages"])
    declarations = "\n".join(f"\tEStep {name}();" for name, _ in spec["stages"])
    lambda_declarations = "\n".join(f"\t{signature};" for signature in lambdas.values())
    execute_return = "" if returns_void else "\treturn MoveTemp(Output);\n"
    class_text = f"""class {class_name}
{{
public:
	explicit {class_name}({constructor_parameters})
{initializers}
	{{ }}
	{class_name}(const {class_name}&) = delete;
	{class_name}& operator=(const {class_name}&) = delete;

	{'[[nodiscard]]' + chr(10) + chr(9) if not returns_void else ''}{return_type} Execute();

private:
	enum class EStep : uint8
	{{
		Continue,
		Finished,
	}};
	using FStep = EStep ({class_name}::*)();

{declarations}

{lambda_declarations}

{parameter_members}
{output_member}{chr(10).join(member_lines)}
}};

{return_type} {class_name}::Execute()
{{
	static constexpr FStep Steps[] = {{
{steps}
	}};
	for (const FStep Step : Steps)
	{{
		if ((this->*Step)() == EStep::Finished) {{ break; }}
	}}
{execute_return}}}

{chr(10).join(stage_definitions)}
{chr(10).join(lambda_texts)}
"""
    class_text = rewrite_captures(class_text, member_names)
    arguments = ", ".join(p["name"] for p in parameters)
    call = f"{class_name}({arguments}).Execute()" if parameters else f"{class_name}().Execute()"
    wrapper_body = f"{{\n\t{'' if returns_void else 'return '}{call};\n}}"
    new_text = (text[: parts["signature_start"]] + class_text + parts["signature_text"] + wrapper_body
                + text[parts["body_close"] + 1:])
    return new_text, report, member_lines, problems, path


def main():
    spec = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
    new_text, report, member_lines, problems, path = build(spec)
    for line in report:
        print(line)
    print("members:", len(member_lines))
    for line in member_lines:
        print(line)
    for problem in problems:
        print("PROBLEM", problem)
    if "--apply" in sys.argv and not problems:
        path.write_bytes(new_text.encode("utf-8"))
        print("written")


if __name__ == "__main__":
    main()
