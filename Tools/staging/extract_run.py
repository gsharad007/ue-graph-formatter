"""Turn FK2GraphFormatter::FormatInternal into FK2GraphFormatter::FFormatRun: one member function per stage.

Usage: extract_run.py [--apply]
Without --apply, prints the members and stages it would create. The stage table below names each stage by the
line its first statement starts on (current file). Declarations that later stages read become members; the
rest stay local to their stage. Listed lambdas become member functions.
"""
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from body_parse import code_mask, top_level_statements  # noqa: E402
from body_decls import declaration_of  # noqa: E402

FILE = pathlib.Path(
    "S:/lab-main-noraw-1/Labrador/Plugins/Development/GraphFormatter/Source/GraphFormatter/Private/K2/K2GraphFormatter.cpp"
)
SIGNATURE = re.compile(r"^FK2FormatResult FK2GraphFormatter::FormatInternal\(", re.M)

STAGES = [
    ("PrepareStyle", 6359), ("CheckFormatPreconditions", 6386), ("RememberSelection", 6422),
    ("CollectGeneratedRouteKeys", 6434), ("ValidateGeneratedRoutes", 6453), ("AddSharedLaneTaps", 6563),
    ("BuildNodeRecords", 6617), ("BuildLayoutNodes", 6638), ("BuildCommentGroups", 6723),
    ("BuildEdgeRecords", 6761), ("AttachGeneratedRoutes", 6865), ("CollectAuthoredLaneChains", 6887),
    ("CollectAuthoredExecKnots", 6963), ("AddLayoutEdges", 7018), ("CollectBoundaryEdges", 7077),
    ("CollectOutsideEdges", 7170), ("CollectGeneratedRouteEdges", 7218), ("BuildReadabilityNodeRecords", 7258),
    ("BuildLayoutSettings", 7284), ("PlanLayout", 7346), ("CollectCoreRouteWaypoints", 7417),
    ("ChooseLayoutAnchor", 7431), ("JoinTidyLoneNodes", 7488), ("ComputeTidyOffsets", 7539),
    ("PlaceLayoutNodes", 7593), ("CollectFixedObstacles", 7646), ("OrderComponents", 7693),
    ("PlaceTidyKnotNets", 7709), ("FindTidyStarts", 7793), ("FindPinnedComponents", 7816),
    ("ResolveComponentCollisions", 7824), ("ApplyComponentShifts", 7962), ("AlignPreservedReroutes", 8023),
    ("PlaceLaneChainKnots", 8101), ("PlaceExecKnots", 8168), ("PlaceEndNodesOnPinRows", 8241),
    ("PlaceKnotNets", 8450), ("SeparateCommentFrames", 8504), ("PlanGeneratedKnots", 8707),
    ("CollectCandidatePositions", 8792), ("ApplyTidyPins", 8811), ("DecideTidySections", 8858),
    ("MeasureCandidate", 9078), ("ReportCandidateAnalysis", 9107), ("ReportPrimaryRegression", 9144),
    ("TryConservativeFallback", 9418), ("RejectUnsafeLayout", 9701), ("CollectNodeChanges", 9722),
    ("CollectAffectedComments", 9736), ("BuildCommentRecords", 9768), ("PlanCommentBounds", 9801),
    ("SplitComments", 9903), ("CollectCommentChanges", 10102), ("GrowCommentsAroundEnclosed", 10142),
    ("RepeatForAbsorbedMembers", 10206), ("ReportCommentGrowth", 10235), ("RecollectCommentChanges", 10253),
    ("ReportEnclosedNonMembers", 10271), ("PrepareRouting", 10338), ("PlanRoutedLayout", 10343),
    ("StopWhenUnchanged", 11188), ("ScoreResult", 11195), ("BeginTransaction", 11209),
    ("ApplyNodeAndCommentMoves", 11237), ("ApplyCommentSplits", 11254), ("ApplyReroutes", 11312),
    ("RollBackFailedReroutes", 11322), ("FinishWhenUnmodified", 11366), ("ClearCommentMetadata", 11391),
    ("MarkGraphModified", 11402), ("ReportOutcome", 11412),
]

LAMBDAS = {
    "IsCommentMember": "bool IsCommentMember(const UEdGraphNode_Comment& Comment, const UEdGraphNode& Candidate) const",
    "EnsurePinRecord": "const FAdapterPinRecord* EnsurePinRecord(UEdGraphPin& RequiredPin)",
    "TidyComponentOf": "int32 TidyComponentOf(const K2Layout::FPlannedNodePosition& LayoutNode, int32 PlannedIndex) const",
    "BuildSliceBoxes": "FSliceBoxes BuildSliceBoxes() const",
    "BuildCommentBands": "TArray<FKnotNetBand> BuildCommentBands() const",
    "BuildRerouteInputs": "void BuildRerouteInputs()",
    "MakeRerouteSettings": "FRerouteSettings MakeRerouteSettings() const",
    "ComputeCommentBounds": "bool ComputeCommentBounds(int32 CommentIndex)",
    "FinalBounds": "FBox2D FinalBounds(const UEdGraphNode& Node) const",
    "SnapToGrid": "FBox2D SnapToGrid(FBox2D Box) const",
    "AbsorbEnclosed": (
        "void AbsorbEnclosed(const UEdGraphNode* Self, const TArray<UEdGraphNode*>& Members, FBox2D& Bounds, "
        "TArray<const UEdGraphNode*>& NonMembers) const"
    ),
}
LAMBDA_BODY_EDITS = {"BuildRerouteInputs": [(" && bReportDiagnostics", "")]}
HOISTED_STRUCTS = {"FCommentSplit"}

MEMBER_OVERRIDES = {
    "LoadedStyle": ("FGraphFormattingStyle LoadedStyle{ FGraphFormattingStyle::LoadForGraph(Graph) };", None),
    "Style": ("const FGraphFormattingStyle& Style{ LoadedStyle };", None),
    "StyleSettings": (
        "TStrongObjectPtr<UFormatterSettings> StyleSettings{\n"
        "\t\tNewObject<UFormatterSettings>(GetTransientPackage(), NAME_None, RF_Transient)\n\t};",
        None,
    ),
    "Settings": ("const UFormatterSettings& Settings{ *StyleSettings.Get() };", None),
    "StraightWireChecks": (
        "TOptional<FK2RerouteRouter::FScopedStraightWireChecks> StraightWireChecks;",
        "StraightWireChecks.Emplace(Style.bStraightWireModel);",
    ),
    "ReadabilityContext": ("TOptional<FReadabilityEvaluationContext> ReadabilityContext;", "EMPLACE"),
}
FORCE_MEMBERS = {"Result", "Transaction", "LoadedStyle", "StyleSettings", "StraightWireChecks"}
OPTIONAL_DEREFERENCE = {"ReadabilityContext"}
PARAMETERS = [
    ("SGraphEditor* const", "GraphEditor"),
    ("UEdGraph&", "Graph"),
    ("const FGraphGeometrySnapshot&", "Geometry"),
    ("const TSet<UEdGraphNode*>&", "Scope"),
    ("const EK2WireRouting", "WireRouting"),
    ("const FAbsorbedCommentMembers&", "AbsorbedMembers"),
    ("const int32", "MembershipPass"),
    ("const TMap<UEdGraphNode*, FVector2D>* const", "TidyPinnedPositions"),
]
REQUEST_FIELDS = {
    "GraphEditor": "Request.GraphEditor", "Graph": "*Request.Graph", "Geometry": "*Request.Geometry",
    "Scope": "*Request.Scope", "WireRouting": "Request.WireRouting", "AbsorbedMembers": "*Request.AbsorbedMembers",
    "MembershipPass": "Request.MembershipPass", "TidyPinnedPositions": "Request.TidyPinnedPositions",
}


def line_of(text, offset):
    return text.count("\n", 0, offset) + 1


def first_code_offset(mask, begin, end):
    return begin + len(mask[begin:end]) - len(mask[begin:end].lstrip())


def statement_line_start(text, offset):
    return text.rfind("\n", 0, offset) + 1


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


def lambda_body(text, mask, begin, end):
    capture = mask.index("[", mask.index("=", begin))
    close_capture = matching(mask, capture, "[", "]")
    open_paren = mask.index("(", close_capture)
    close_paren = matching(mask, open_paren, "(", ")")
    open_brace = mask.index("{", close_paren)
    close_brace = matching(mask, open_brace, "{", "}")
    return text[open_brace + 1:close_brace]


def dedent(block):
    lines = block.split("\n")
    return "\n".join(line[1:] if line.startswith("\t") else line for line in lines)


def is_lambda_brace(mask, index):
    before = mask[:index].rstrip()
    if before.endswith("]"):
        return True
    if before.endswith("mutable"):
        before = before[: -len("mutable")].rstrip()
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


def stage_returns(text, mask):
    returns = []
    stack = []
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


def rewrite_returns(body):
    mask = code_mask(body)
    pieces = []
    cursor = 0
    converted = []
    for begin, end in stage_returns(body, mask):
        expression = body[begin + len("return"):end - 1].strip()
        line_start = statement_line_start(body, begin)
        indent = re.match(r"[ \t]*", body[line_start:begin]).group(0)
        if expression == "Result":
            replacement = "return EStep::Finished;"
        else:
            replacement = f"Result = {expression};\n{indent}return EStep::Finished;"
        converted.append(expression.split("\n")[0][:60])
        pieces.append(body[cursor:begin])
        pieces.append(replacement)
        cursor = end
    pieces.append(body[cursor:])
    return "".join(pieces), converted


def member_type(type_text):
    words = " ".join(type_text.split())
    if words.startswith("constexpr "):
        return None
    if "&" in words:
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
    plain_type = member_type(type_text)
    if tail == ";":
        return ""
    if tail == "=":
        return f"{name} {rest}"
    return f"{name} = {plain_type}{rest}"


def word_pattern(name):
    return re.compile(r"(?<![\w.>:])" + re.escape(name) + r"\b")


def main():
    apply = "--apply" in sys.argv
    text = FILE.read_text(encoding="utf-8")
    mask = code_mask(text)
    signature = SIGNATURE.search(text).start()
    start_line = line_of(text, signature)
    statements = top_level_statements(text, mask, start_line)
    body_open = mask.index("{", signature)
    body_close = matching(mask, body_open, "{", "}")
    stage_starts = [line for _, line in STAGES]

    records = []
    for begin, end in statements:
        code = first_code_offset(mask, begin, end)
        first_line = line_of(text, code)
        stage = max(i for i, line in enumerate(stage_starts) if line <= first_line)
        declaration = declaration_of(mask[begin:end])
        name = declaration[1] if declaration else None
        kind = "statement"
        if declaration and name in LAMBDAS:
            kind = "lambda"
        elif re.match(r"\s*struct\s+(\w+)", mask[begin:end]) and re.match(r"\s*struct\s+(\w+)", mask[begin:end]).group(1) in HOISTED_STRUCTS:
            kind = "hoist"
        elif declaration:
            kind = "declaration"
        records.append({"begin": statement_line_start(text, code), "end": end, "stage": stage, "kind": kind,
                        "name": name, "type": declaration[0] if declaration else None, "line": first_line})

    usage_units = {}
    for record in records:
        unit = ("lambda", record["name"]) if record["kind"] == "lambda" else ("stage", record["stage"])
        usage_units.setdefault(unit, []).append(mask[record["begin"]:record["end"]])
    unit_text = {unit: "\n".join(parts) for unit, parts in usage_units.items()}

    members = []
    for record in records:
        if record["kind"] != "declaration":
            continue
        own = ("stage", record["stage"])
        pattern = word_pattern(record["name"])
        statement_mask = mask[record["begin"]:record["end"]]
        own_text = unit_text[own].replace(statement_mask, "", 1)
        used_elsewhere = any(pattern.search(body) for unit, body in unit_text.items() if unit != own)
        if used_elsewhere or record["name"] in FORCE_MEMBERS or record["name"] in MEMBER_OVERRIDES:
            record["member"] = True
            members.append(record)
        else:
            record["member"] = False

    stage_bodies = {i: [] for i in range(len(STAGES))}
    lambda_definitions = {}
    hoisted = []
    for record in records:
        statement = text[record["begin"]:record["end"]]
        if record["kind"] == "lambda":
            body = dedent(lambda_body(text, mask, record["begin"], record["end"]))
            for old, new in LAMBDA_BODY_EDITS.get(record["name"], []):
                body = body.replace(old, new)
            lambda_definitions[record["name"]] = body
            continue
        if record["kind"] == "hoist":
            hoisted.append(dedent(statement.strip("\n")))
            continue
        if record["kind"] == "declaration" and record.get("member"):
            override = MEMBER_OVERRIDES.get(record["name"])
            indent = statement[: len(statement) - len(statement.lstrip())]
            if override and override[1] == "EMPLACE":
                initializer = statement.strip()
                initializer = initializer[initializer.index("{"):].rstrip(";")
                statement = f"{indent}{record['name']}.Emplace(FReadabilityEvaluationContext{initializer});"
            elif override:
                statement = f"{indent}{override[1]}" if override[1] else ""
            else:
                rewritten = rewrite_declaration(statement, record["type"], record["name"])
                statement = f"{indent}{rewritten}" if rewritten else ""
        if statement:
            stage_bodies[record["stage"]].append(statement)

    member_lines = []
    for record in members:
        override = MEMBER_OVERRIDES.get(record["name"])
        if override:
            member_lines.append("\t" + override[0])
            continue
        plain = member_type(record["type"])
        if plain is None:
            print("NEEDS OVERRIDE:", record["name"], record["type"])
            continue
        member_lines.append(f"\t{plain} {record['name']}{{}};")

    def finish(body):
        body = re.sub(r"\bbRouteWires\b", "RoutesWires()", body)
        body = body.replace("BuildRerouteInputs(true)", "BuildRerouteInputs()")
        for name in OPTIONAL_DEREFERENCE:
            body = re.sub(r"(?<![\w.>:])" + name + r"\b(?!\.Emplace)", f"(*{name})", body)
        return body

    stage_definitions = []
    report = []
    for index, (name, _) in enumerate(STAGES):
        body = "\n" + "\n".join(statement.rstrip() for statement in stage_bodies[index])
        body, converted = rewrite_returns(body)
        body = finish(body)
        report.append(f"{name}: {body.count(chr(10)) + 1} lines, returns {converted}")
        stage_definitions.append(
            f"FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::{name}()\n{{{body}\n\treturn EStep::Continue;\n}}\n"
        )
    lambda_texts = []
    for name, signature_text in LAMBDAS.items():
        body = finish(lambda_definitions[name])
        return_type, rest = signature_text.split(" ", 1) if not signature_text.startswith("const ") else (
            signature_text.rsplit(" " + name + "(", 1)[0], signature_text[len(signature_text.rsplit(" " + name + "(", 1)[0]) + 1:]
        )
        qualified = f"{return_type} FK2GraphFormatter::FFormatRun::{rest}"
        lambda_texts.append(f"{qualified}\n{{{body}}}\n")

    for line in report:
        print(line)
    print("members:", len(member_lines))
    for line in member_lines:
        print(line)
    if not apply:
        return

    parameter_members = "\n".join(f"\t{kind} {name};" for kind, name in PARAMETERS)
    parameter_init = "\n".join(
        f"\t{', ' if i else ': '}{name}({REQUEST_FIELDS[name]})" for i, (_, name) in enumerate(PARAMETERS)
    )
    stage_declarations = "\n".join(f"\tEStep {name}();" for name, _ in STAGES)
    lambda_declarations = "\n".join(f"\t{signature};" for signature in LAMBDAS.values())
    steps = "\n".join(f"\t\t&FFormatRun::{name}," for name, _ in STAGES)
    class_text = f"""{chr(10).join(hoisted)}

class FK2GraphFormatter::FFormatRun
{{
public:
	explicit FFormatRun(const FFormatRequest& Request);
	FFormatRun(const FFormatRun&) = delete;
	FFormatRun& operator=(const FFormatRun&) = delete;

	[[nodiscard]]
	FK2FormatResult Execute();

private:
	enum class EStep : uint8
	{{
		Continue,
		Finished,
	}};
	using FStep = EStep (FFormatRun::*)();

	[[nodiscard]]
	bool RoutesWires() const {{ return WireRouting == EK2WireRouting::Route; }}

{stage_declarations}

{lambda_declarations}

{parameter_members}
{chr(10).join(member_lines)}
}};

FK2GraphFormatter::FFormatRun::FFormatRun(const FFormatRequest& Request)
{parameter_init}
{{ }}

FK2FormatResult FK2GraphFormatter::FFormatRun::Execute()
{{
	static constexpr FStep Steps[] = {{
{steps}
	}};
	for (const FStep Step : Steps)
	{{
		if ((this->*Step)() == EStep::Finished) {{ break; }}
	}}
	return MoveTemp(Result);
}}

{chr(10).join(stage_definitions)}
{chr(10).join(lambda_texts)}
FK2FormatResult FK2GraphFormatter::FormatInternal(const FFormatRequest& Request)
{{
	FFormatRun Run(Request);
	return Run.Execute();
}}"""
    new_text = text[:signature] + class_text + text[body_close + 1:]
    FILE.write_bytes(new_text.encode("utf-8"))
    print("written")


main()
