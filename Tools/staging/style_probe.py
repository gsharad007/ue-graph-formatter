"""Write or remove probe .graph-format files under Content/__GFProbe for GraphFormatter.ShowSettings.

Usage: style_probe.py write | remove | extract LOG OUT
extract keeps only the LogGraphFormatter lines printed by ShowSettings, without timestamps.
"""
import pathlib
import re
import shutil
import sys

PROBE = pathlib.Path("S:/lab-main-noraw-1/Labrador/Content/__GFProbe")

VALID = """Version = 1
LayoutMode = PreserveHumanLayout
PreserveLayoutMethod = MinimalMoves
CellSize = 96
ColumnGap = 0
DataNodeGapCells = 3
GridSnap = EveryNode
EventGroupOrder = Lifecycle
EventGroupGridCells = 7
EventGroupMinGapCells = 2
AlignEventGroupBounds = true
DocumentOrigin = GraphOrigin
EventGroupDataFlow = ShiftRight
BoundEventColumn = BeforeBinder
InputLayout = StackFromConsumerTop
BranchPathGapCells = 5
BranchPathClearsOverlapsOnly = false
BranchPathPacking = 1
JoinedNodesOnMainLineSide = FALSE
UnwiredExecInputBesideReader = false
EndNodesOnPinRows = false
CommentPadding = 1024
NestedCommentsGrowParents = false
CommentSplitSkipsRerouteOnlyParts = false
AuthoredRerouteStaysInComment = false
RequireStableResult = false
CrossingReductionSweeps = 32
WorkBudgetPerPass = 1000
RouteWiresOnFormat = true
RouteDataWires = false
LongDataWireColumns = 64
ReplaceAuthoredReroutes = true
ObstacleClearance = 0
RouteSearchStep = 1
WireModel = straight
ColumnReroutes = true
MaxReroutesPerWire = 1
LaneRowSpacing = 40.5
LaneMaxDistanceCells = 0
LaneReroutes = Branches
LaneBranchReroute = NextEntry
LaneEndsAtPreviousColumn = false
WiresFromOnePinShareLane = false
SharedLaneSingleSide = false
LaneClearsOnlyNearReroutes = true
LaneClimbsToUpperReaders = true
LaneBundlesFromOneNode = TogetherBelow
ReserveRowsForDataWires = RowsOnly
NearMissWireTakesLane = false
LaneEndsWithCornerReroute = false
CornerClimbInColumnGap = false
EntryOrder = Begin*
EntryOrder = *
GenericAlgorithm = LayerSweep
GenericLayerGap = 0
GenericNodeGap = 1024
GenericCommentPadding = 1
GenericCrossingReductionSweeps = 100
GenericGroupBlueprintInputs = false
GenericInputGroupSpacingScale = 10
DisableFormat = true
"""

LEGACY = """Version = 1
InheritParentConfig = false
MinimumProviderGapCells = 2
RequireFixedPoint = false
BranchSliceGapCells = 3
MaxRerouteKnotsPerWire = 4
LaneBranchKnot = NextEntry
LanePitch = Cell
LaneStyle = Layout
CleanUpReroutes = true
SubsectionGapCells = 2
SubsectionMinGapCells = 1
SubsectionOrder = Authored
AlignSubsectionBounds = true
SubsectionDataFlow = Ignore
AllowSequenceInsertion = false
MinimumColumnGapCells = 1
cellsize = 64
"""

INVALID = """Version = x
InheritParentConfig = maybe
AllowSequenceInsertion = true
MinimumColumnGapCells = 2
LayoutMode = Something
PreserveLayoutMethod = x
CellSize = 0
ColumnGap = 1025
DataNodeGapCells = 65
GridSnap = yes
InputLayout = Below
BranchPathPacking = 7
LaneRowSpacing = 0
LaneRulePreset = Fancy
EntryOrder =
GenericInputGroupSpacingScale = 0
GenericAlgorithm = Nope
CrossingReductionSweeps = 33
WorkBudgetPerPass = 999
UnknownRuleName = 1
JoinedNodesOnMainLineSide = 1
LaneMaxDistanceCells = -1
LaneRulePreset = Classic
"""

FILES = {"A": VALID, "B": LEGACY, "C": INVALID}
LINE = re.compile(r"LogGraphFormatter: (?:Display: )?(.*)$")


def write():
    for name, text in FILES.items():
        folder = PROBE / name
        folder.mkdir(parents=True, exist_ok=True)
        (folder / ".graph-format").write_text(text, encoding="utf-8")
    print("probe written", PROBE)


def remove():
    shutil.rmtree(PROBE, ignore_errors=True)
    print("probe removed")


def extract(log_path, out_path):
    kept = []
    for line in pathlib.Path(log_path).read_text(encoding="utf-8", errors="replace").splitlines():
        match = LINE.search(line)
        if match:
            kept.append(match.group(1))
    pathlib.Path(out_path).write_text("\n".join(kept) + "\n", encoding="utf-8")
    print(len(kept), "lines kept")


if sys.argv[1] == "write":
    write()
elif sys.argv[1] == "remove":
    remove()
elif sys.argv[1] == "extract":
    extract(sys.argv[2], sys.argv[3])
