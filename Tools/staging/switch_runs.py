"""Run the corpus with non-default switch sets so the refactored branches are exercised.

Usage: switch_runs.py PREFIX [SET ...]
SET names: A, B, A_tidy, C, D, BP1, BP2, BP3. With no SET, runs A, B and A_tidy.
Writes one scorecard run named PREFIX_SET for each set.
"""
import subprocess
import sys

HARNESS = "S:/lab-main-noraw-1/Labrador/Saved/GraphFormatterHarness"
SET_A = [
    "StrictWireUnderNodeTest=OnAndTryNearWires",
    "RoutesAvoidOtherBranchPaths=OnWithCellClearance",
    "LaneTakesFirstFreeRow=1",
    "RerouteDropClearsEndNode=1",
    "RouteThroughGapsBetweenGroups=1",
    "SkipFarSegmentPairs=RetryBackwardOrUnderNode",
    "AllowExecOutputReroutes=1",
    "LaneReservesRerouteSpanOnly=1",
    "AuthoredReroutesTryStraight=1",
    "AuthoredReroutesMayGoAbove=1",
    "GeneratedLanesMayGoAbove=FewerCrossings",
]
SET_B = [
    "StrictWireUnderNodeTest=On",
    "RoutesAvoidOtherBranchPaths=On",
    "LaneTakesFirstFreeRow=1",
    "RouteThroughGapsBetweenGroups=1",
    "SkipFarSegmentPairs=RetryBackward",
    "GeneratedLanesMayGoAbove=LessTravel",
    "AuthoredReroutesTryStraight=1",
]
SET_C = [
    "rule.LaneBundlesFromOneNode=TogetherBelow",
    "rule.SharedLaneSingleSide=false",
    "rule.LaneBranchReroute=NextEntry",
    "rule.ReserveRowsForDataWires=On",
    "rule.NearMissWireTakesLane=false",
    "NearMissLaneOnlyIfSiblingUnderNode=1",
    "RetryLanesUntilStable=1",
]
SET_D = [
    "rule.WiresFromOnePinShareLane=false",
    "rule.LaneReroutes=ColumnEdges",
    "rule.LaneClimbsToUpperReaders=false",
    "rule.LaneEndsWithCornerReroute=false",
    "RetryLanesUntilStable=1",
]
SET_BP1 = ["rule.BranchPathPacking=WholePath", "BranchPathPullsTowardMainLine=1"]
SET_BP2 = ["rule.BranchPathPacking=ColumnsAndWires"]
SET_BP3 = ["rule.BranchPathPacking=WholePath", "rule.BranchPathClearsOverlapsOnly=false"]
FULL = "assets=S:/lab-main-noraw-1/Labrador/Saved/Scorecard/touched_3mo/assets.txt"
RUNS = {
    "DOC": ("doc", []),
    "TIDY": ("tidy", []),
    "COLR": ("doc", ["rule.ColumnReroutes=true"]),
    "SO1": ("doc", ["StraightOutputChoice=FirstWired"]),
    "SO2": ("doc", ["StraightOutputChoice=FirstNotDeadEnd"]),
    "SO3": ("doc", ["StraightOutputChoice=FirstNotDeadEndUnlessShort"]),
    "SO4": ("doc", ["StraightOutputChoice=FirstUnlessShorterByTwo"]),
    "OD1": ("doc", ["OrderGroupsByDataFlow=ProviderAboveReader"]),
    "OD2": ("doc", ["OrderGroupsByDataFlow=ReadersFollowProvider"]),
    "MM": ("tidy", ["rule.PreserveLayoutMethod=MinimalMoves", FULL]),
    "PRES": ("tidy", [FULL]),
    "ESW": ("doc", ["EndNodeStepsSkipWireRows=1"]),
    "KCE": ("tidy", ["PreserveLayoutKeepsCommentEdges=1", FULL]),
    "CWD": ("doc", ["CrossingWeaveDistance=24"]),
    "WB": ("doc", ["rule.WorkBudgetPerPass=20000"]),
    "EO": ("doc", ["rule.BoundEventOrder=EntryOrder"]),
    "BP1": ("doc", SET_BP1),
    "BP2": ("doc", SET_BP2),
    "BP3": ("doc", SET_BP3),
    "A": ("doc", SET_A),
    "B": ("doc", SET_B),
    "A_tidy": ("tidy", SET_A),
    "C": ("doc", SET_C),
    "D": ("doc", SET_D),
}

prefix = sys.argv[1]
names = sys.argv[2:] or ["A", "B", "A_tidy"]
for name in names:
    mode, switches = RUNS[name]
    argv = [sys.executable, "-B", "run_set.py", mode, f"{prefix}_{name}", *switches]
    code = subprocess.run(argv, cwd=HARNESS).returncode
    print(f"{prefix}_{name} exit {code}", flush=True)
    if code != 0:
        sys.exit(code)
