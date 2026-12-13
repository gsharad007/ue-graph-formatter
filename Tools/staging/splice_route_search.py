import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
TARGET = ROOT / "Source/GraphFormatter/Private/K2/K2RerouteRouter.cpp"
NEW_CLASS = pathlib.Path(__file__).with_name("route_search_new.cpp")

RETRY_FUNCTIONS = """
struct FRouteSearchRun
{
\tFRouteSearchResult Result;
\tFRoutePlanningBudget Budget;
};

[[nodiscard]]
FRouteSearchRun RunRouteSearch(const FRouteSearchInputs& Inputs, FRoutePlanningBudget Budget, TArray<FString>& Diagnostics)
{
\tFRouteSearchResult Result = FRouteSearch(Inputs, Budget, &Diagnostics).Run();
\treturn FRouteSearchRun{ MoveTemp(Result), Budget };
}

[[nodiscard]]
bool ShouldRetrySkippingFarPairs(const FRouteSearchInputs& Inputs, const FRouteSearchRun& First)
{
\tconst FRerouteSettings& Settings = Inputs.Settings;
\tconst bool bBackwardAllowed =
\t\t!Settings.bRetryBackwardOnly || IsBackwardRerouteEdge(Inputs.Edge, Settings, Inputs.GridSize);
\treturn First.Budget.bExhausted && Settings.bRetryObstructedSkipFar && !First.Budget.bSkipFarPairs
\t\t&& First.Result.DirectWire == EDirectWireCondition::ObstructedOrBackward && bBackwardAllowed;
}

[[nodiscard]]
bool IsUsableRetry(const FRouteSearchRun& Retry)
{ return !Retry.Budget.bExhausted && Retry.Result.DirectWire == EDirectWireCondition::ObstructedOrBackward; }

[[nodiscard]]
FRouteSearchRun SearchRoute(const FRouteSearchInputs& Inputs, const int32 ComparisonBudget, TArray<FString>& Diagnostics)
{
\tFRoutePlanningBudget FirstBudget(ComparisonBudget);
\tFirstBudget.bSkipFarPairs = Inputs.Settings.bSkipFarSegmentPairs;
\tFRouteSearchRun First = RunRouteSearch(Inputs, FirstBudget, Diagnostics);
\tif (!ShouldRetrySkippingFarPairs(Inputs, First)) { return First; }
\tFRoutePlanningBudget RetryBudget(ComparisonBudget);
\tRetryBudget.bSkipFarPairs = true;
\tFRouteSearchRun Retry = RunRouteSearch(Inputs, RetryBudget, Diagnostics);
\treturn IsUsableRetry(Retry) ? Retry : First;
}
"""

OLD_CALL_START = "\t\tERouteRequirement RouteRequirement = ERouteRequirement::Optional;\n"
OLD_CALL_END = "\t\tif (RouteRequirement == ERouteRequirement::Required) { Result.RequiredRouteKeys.Add(Edge.StableKey); }\n"
NEW_CALL = (
    "\t\tconst FRouteSearchInputs SearchInputs{ Edge, Obstacles, DirectObstacles, ReservedRoutes, Settings, GridSize };\n"
    "\t\tFRouteSearchRun Search = SearchRoute(SearchInputs, PerEdgePlanningBudget, Result.Diagnostics);\n"
    "\t\tif (Search.Result.Requirement == ERouteRequirement::Required) { Result.RequiredRouteKeys.Add(Edge.StableKey); }\n"
)
USE_RENAMES = [
    ("\t\tif (PlanningBudget.bExhausted)\n", "\t\tif (Search.Budget.bExhausted)\n"),
    ("\t\tif (Waypoints.IsEmpty())\n", "\t\tif (Search.Result.Waypoints.IsEmpty())\n"),
    ("\t\t\tif (RouteRequirement == ERouteRequirement::Required)\n", "\t\t\tif (Search.Result.Requirement == ERouteRequirement::Required)\n"),
    ("*Edge.StableKey, *PlanningFailure));", "*Edge.StableKey, *Search.Result.Failure));"),
    ("PlannedRoute.Waypoints = MoveTemp(Waypoints);", "PlannedRoute.Waypoints = MoveTemp(Search.Result.Waypoints);"),
]


def replace_once(text, old, new):
    count = text.count(old)
    if count != 1:
        sys.exit(f"expected one match, found {count}: {old[:70]!r}")
    return text.replace(old, new)


def main():
    raw = TARGET.read_bytes().decode("utf-8")
    eol = "\r\n" if "\r\n" in raw else "\n"
    text = raw.replace("\r\n", "\n")
    start = text.index("TArray<FVector2D> BuildRoute(\n")
    end_marker = "\n}\n\nFGuid MakeDeterministicGuid("
    end = text.index(end_marker, start) + len("\n}\n")
    new_class = NEW_CLASS.read_text(encoding="utf-8").replace("\r\n", "\n").rstrip("\n") + "\n" + RETRY_FUNCTIONS
    text = text[:start] + new_class + text[end:]
    call_start = text.index(OLD_CALL_START)
    call_end = text.index(OLD_CALL_END, call_start) + len(OLD_CALL_END)
    text = text[:call_start] + NEW_CALL + text[call_end:]
    for old, new in USE_RENAMES:
        text = replace_once(text, old, new)
    if "BuildRoute(" in text:
        sys.exit("BuildRoute still referenced")
    TARGET.write_bytes(text.replace("\n", eol).encode("utf-8"))
    print(f"spliced, eol={'CRLF' if eol == chr(13) + chr(10) else 'LF'}")


main()
