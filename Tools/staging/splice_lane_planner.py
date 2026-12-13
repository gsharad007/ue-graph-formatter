import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TARGET = ROOT / "Source/GraphFormatter/Private/K2/K2GraphFormatter.cpp"
NEW_CODE = pathlib.Path(__file__).with_name("lane_planner_new.cpp")
CLEARANCE_LINE = re.compile(r"\t+ELaneClearance Clearance = ELaneClearance::Blocked;\n")


def replace_once(text, old, new):
    count = text.count(old)
    if count != 1:
        sys.exit(f"expected one match, found {count}: {old[:80]!r}")
    return text.replace(old, new)


def call_end(text, start):
    depth = 0
    index = text.index("(", start)
    while True:
        if text[index] == "(":
            depth += 1
        elif text[index] == ")":
            depth -= 1
            if depth == 0:
                return text.index(";", index) + 1
        index += 1


def replace_call(text, head, replacement):
    start = text.index(head)
    end = call_end(text, start)
    if "LanesNearerSide" not in text[start:end]:
        sys.exit(f"unexpected call at {head!r}")
    line_start = text.rindex("\n", 0, start) + 1
    previous_start = text.rindex("\n", 0, line_start - 1) + 1
    if CLEARANCE_LINE.fullmatch(text[previous_start:line_start]):
        return text[:previous_start] + text[line_start:start] + replacement + text[end:]
    return text[:start] + replacement + text[end:]


def main():
    raw = TARGET.read_bytes().decode("utf-8")
    eol = "\r\n" if "\r\n" in raw else "\n"
    text = raw.replace("\r\n", "\n")

    start = text.index("[[nodiscard]]\nTArray<FVector2D> PlanRerouteLane(\n")
    end_marker = "\treturn Chosen;\n}\n\n[[nodiscard]]\nTMap<UEdGraphNode*, FVector2D> PlaceAuthoredLaneChains("
    end = text.index(end_marker, start) + len("\treturn Chosen;\n}\n")
    new_code = NEW_CODE.read_text(encoding="utf-8").replace("\r\n", "\n").rstrip("\n") + "\n"
    text = text[:start] + new_code + text[end:]

    text = replace_once(
        text,
        "\t\tELaneClearance Clearance = ELaneClearance::Blocked;\n"
        "\t\tconst TArray<FVector2D> Chosen = PlanRerouteLane(\n"
        "\t\t\tRequest,\n"
        "\t\t\tObstacles,\n"
        "\t\t\tOutLanes,\n"
        "\t\t\tCell,\n"
        "\t\t\tMicrogrid,\n"
        "\t\t\tELaneEdges::Ordinary,\n"
        "\t\t\tChain.Knots.Num(),\n"
        "\t\t\tEUnclearLane::Accept,\n"
        "\t\t\tClearance,\n"
        "\t\t\tOtherWires != nullptr ? 2 : 0\n"
        "\t\t);\n",
        "\t\tFLanePlanOptions ChainLaneOptions;\n"
        "\t\tChainLaneOptions.Cell = Cell;\n"
        "\t\tChainLaneOptions.Microgrid = Microgrid;\n"
        "\t\tChainLaneOptions.LaneEdges = ELaneEdges::Ordinary;\n"
        "\t\tChainLaneOptions.MaxKnots = Chain.Knots.Num();\n"
        "\t\tChainLaneOptions.UnclearLane = EUnclearLane::Accept;\n"
        "\t\tChainLaneOptions.OtherSide = OtherWires != nullptr ? ELaneOtherSide::FewerCrossings : ELaneOtherSide::Off;\n"
        "\t\tconst FLanePlan ChainLane = PlanRerouteLane(Request, Obstacles, OutLanes, ChainLaneOptions);\n"
        "\t\tconst TArray<FVector2D>& Chosen = ChainLane.Centres;\n"
        "\t\tconst ELaneClearance Clearance = ChainLane.Clearance;\n",
    )
    text = replace_once(
        text,
        "\t\t\tconst int32 LanesNearerSide =\n"
        "\t\t\t\tReadChoiceSwitch(CVarGeneratedLanesMayGoAbove, GeneratedLanesMayGoAboveChoices, 0);\n",
        "\t\t\tconst ELaneOtherSide LanesNearerSide = static_cast<ELaneOtherSide>(\n"
        "\t\t\t\tReadChoiceSwitch(CVarGeneratedLanesMayGoAbove, GeneratedLanesMayGoAboveChoices, 0)\n"
        "\t\t\t);\n"
        "\t\t\tFLanePlanOptions GeneratedLaneOptions;\n"
        "\t\t\tGeneratedLaneOptions.Cell = LayoutCellSize;\n"
        "\t\t\tGeneratedLaneOptions.Microgrid = GridSize;\n"
        "\t\t\tGeneratedLaneOptions.LaneEdges = Style.bColumnReroutes ? ELaneEdges::Column : ELaneEdges::Ordinary;\n"
        "\t\t\tGeneratedLaneOptions.MaxKnots = LaneSettings.MaxKnotsPerWire;\n"
        "\t\t\tGeneratedLaneOptions.UnclearLane = EUnclearLane::Reject;\n"
        "\t\t\tGeneratedLaneOptions.OtherSide = LanesNearerSide;\n",
    )
    text = replace_once(
        text, "\t\t\t\tif (LanesNearerSide == 2)\n", "\t\t\t\tif (LanesNearerSide == ELaneOtherSide::FewerCrossings)\n"
    )
    text = replace_once(
        text,
        "\t\t\t\tELaneClearance TrunkClearance = ELaneClearance::Blocked;\n\t\t\t\tFLaneRequest TrunkRequest",
        "\t\t\t\tFLaneRequest TrunkRequest",
    )
    text = replace_call(
        text,
        "const TArray<FVector2D> Trunk = PlanRerouteLane(",
        "const TArray<FVector2D> Trunk =\n"
        "\t\t\t\t\tPlanRerouteLane(TrunkRequest, LaneObstacles, DocumentLanes, GeneratedLaneOptions).Centres;",
    )
    text = replace_call(
        text,
        "TArray<FVector2D> Centres = PlanRerouteLane(",
        "TArray<FVector2D> Centres =\n"
        "\t\t\t\t\t\t\t\tPlanRerouteLane(Request, LaneObstacles, DocumentLanes, GeneratedLaneOptions).Centres;",
    )
    text = replace_call(
        text,
        "TArray<FVector2D> Centres = PlanRerouteLane(",
        "TArray<FVector2D> Centres =\n"
        "\t\t\t\t\t\tPlanRerouteLane(MakeLaneRequest(Index), LaneObstacles, DocumentLanes, GeneratedLaneOptions).Centres;",
    )
    if "TrunkClearance" in text or "LanesNearerSide\n" in text or text.count("PlanRerouteLane(") != 5:
        sys.exit(f"old call shape remains; PlanRerouteLane( count {text.count('PlanRerouteLane(')}")
    TARGET.write_bytes(text.replace("\n", eol).encode("utf-8"))
    print("spliced")


main()
