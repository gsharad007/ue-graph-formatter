// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatRun.h"

namespace GraphFormatter::K2
{
namespace Detail
{
TAutoConsoleVariable<int32> CVarLoopNodesOwnColumns(
	TEXT("GraphFormatter.Experiment.LoopNodesOwnColumns"),
	0,
	TEXT("Reflow: the nodes of an execution loop (wires that lead back to an earlier node) each take their own column ")
		TEXT("in exec order from the loop's entry, so only the wire that closes the loop points backward. 0 (default): the ")
			TEXT("loop's nodes share one column.")
);

TAutoConsoleVariable<int32> CVarBranchPathPullsTowardMainLine(
	TEXT("GraphFormatter.Experiment.BranchPathPullsTowardMainLine"),
	0,
	TEXT("Reflow: a branch path may also move up toward the main line until it is BranchPathGapCells clear of the ")
		TEXT("nodes in its columns. 0 (default): branch paths only move down, away from the main line.")
);

TAutoConsoleVariable<int32> CVarLaneReservesRerouteSpanOnly(
	TEXT("GraphFormatter.Experiment.LaneReservesRerouteSpanOnly"),
	0,
	TEXT("Routing: a new lane reserves its row only between its first and last reroute, not from pin to pin, so another ")
		TEXT("lane can reuse the rest of the row. The other lane stays one cell away, the paths may not cross, and neither ")
			TEXT("passes within half a reroute of the other. 0 (default): the row is reserved from pin to pin.")
);

TAutoConsoleVariable<int32> CVarAllowExecOutputReroutes(
	TEXT("GraphFormatter.Experiment.AllowExecOutputReroutes"),
	0,
	TEXT("Routing: add reroutes to an exec wire whose output pin has only that one link. 0 (default): such routes are ")
		TEXT("refused, because the Blueprint schema would break the output's other links when the reroute connects.")
);
TAutoConsoleVariable<FString> CVarSkipFarSegmentPairs(
	TEXT("GraphFormatter.Experiment.SkipFarSegmentPairs"),
	TEXT("Off"),
	TEXT("Routing: segment pairs whose boxes are too far apart to touch are skipped without charging the routing work ")
		TEXT("budget. On: always; results of every test are unchanged. RetryBackwardOrUnderNode: only a wire that ran ")
			TEXT("out of budget is planned again this way, and keeps the new result only when its direct wire runs backward ")
				TEXT("or passes under a node. RetryBackward: as RetryBackwardOrUnderNode, for backward wires only. Off ")
					TEXT("(default): every pair is charged. Numbers 0-3 also work.")
);
TAutoConsoleVariable<FString> CVarStrictWireUnderNodeTest(
	TEXT("GraphFormatter.Experiment.StrictWireUnderNodeTest"),
	TEXT("Off"),
	TEXT("Routing: On: a direct wire counts as passing under a node only when its drawn path enters a node box other ")
		TEXT("than its two ends, as the scorecard counts it. OnAndTryNearWires: as On, and a wire that only comes near a ")
			TEXT("node still tries routes, keeping one only when it removes a crossing and adds none. Off (default): node ")
				TEXT("boxes grow by the obstacle clearance, and half of each end node counts. Numbers 0-2 also work.")
);

TAutoConsoleVariable<int32> CVarNearMissLaneOnlyIfSiblingUnderNode(
	TEXT("GraphFormatter.Experiment.NearMissLaneOnlyIfSiblingUnderNode"),
	0,
	TEXT("WireModel = Straight only, with NearMissWireTakesLane = false: a wire that comes near a node takes a lane ")
		TEXT("only when another wire from the same output pin passes under a node. 0 (default): off.")
);
TAutoConsoleVariable<FString> CVarRoutesAvoidOtherBranchPaths(
	TEXT("GraphFormatter.Experiment.RoutesAvoidOtherBranchPaths"),
	TEXT("Off"),
	TEXT("Routing: a new route may not pass through the rows of a branch path that holds neither end of its wire, and ")
		TEXT("lanes just outside the ends' own branch path are tried first. On: those lanes keep the obstacle clearance. ")
			TEXT("OnWithCellClearance: they need one cell. Off (default). Numbers 0-2 also work.")
);

TAutoConsoleVariable<int32> CVarLaneTakesFirstFreeRow(
	TEXT("GraphFormatter.Experiment.LaneTakesFirstFreeRow"),
	0,
	TEXT("Routing: a route lane moves out to the first row whose span is free of other routes' horizontal runs, and runs that share a row or column are found from those runs instead of by comparing every pair of segments. 0 (default): pair scoring.")
);

TAutoConsoleVariable<int32> CVarKeepAuthoredEventOrder(
	TEXT("GraphFormatter.Experiment.KeepAuthoredEventOrder"),
	0,
	TEXT("Reflow: events and functions in the same EntryOrder band keep the user's top-to-bottom order. 0 (default): ")
		TEXT("they sort by name, so the user's positions never decide the order.")
);
TAutoConsoleVariable<int32> CVarSharedTargetMajoritySide(
	TEXT("GraphFormatter.Experiment.SharedTargetMajoritySide"),
	0,
	TEXT("Reflow: a node that several exec outputs of one Branch or Sequence lead to sits on the side of the main line ")
		TEXT("where most of those outputs are; a tie keeps its first output's side. 0 (default): its first output's side.")
);

TAutoConsoleVariable<int32> CVarRouteThroughGapsBetweenGroups(
	TEXT("GraphFormatter.Experiment.RouteThroughGapsBetweenGroups"),
	0,
	TEXT("Routing: a wire between two event groups may leave along a free row beside its own group, cross the groups ")
		TEXT("between in a vertical gap clear of their nodes, and enter along a free row beside the other group. 0 ")
			TEXT("(default): it climbs only beside its pins.")
);

TAutoConsoleVariable<int32> CVarRerouteDropClearsEndNode(
	TEXT("GraphFormatter.Experiment.RerouteDropClearsEndNode"),
	0,
	TEXT("Routing: the vertical piece of a route beside an end pin moves out along the grid until its reroute clears ")
		TEXT("that node. 0 (default): it sits one routing channel from the pin, so on a grid-aligned node the reroute ")
			TEXT("overlaps the node and the route is refused.")
);
TAutoConsoleVariable<FString> CVarOrderGroupsByDataFlow(
	TEXT("GraphFormatter.Experiment.OrderGroupsByDataFlow"),
	TEXT("Off"),
	TEXT("Reflow: within an EntryOrder band, an event group that reads a value from another group comes below it. ")
		TEXT("ProviderAboveReader: the group that provides the value moves up to just above its first reader. ")
			TEXT("ReadersFollowProvider: also, readers follow right after their provider. Off (default): band, then name. ")
				TEXT("Numbers 0-2 also work.")
);

TAutoConsoleVariable<int32> CVarAuthoredReroutesTryStraight(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesTryStraight"),
	0,
	TEXT("Reflow: a user's chain of data reroutes first tries a run on its reader's pin row (reroutes evenly spread when ")
		TEXT("the pins share a row, else grouped before the reader) and takes it when no reroute sits on a node and the ")
			TEXT("drawn wire passes under none. 0 (default): always a lane below its ends.")
);

TAutoConsoleVariable<int32> CVarAuthoredReroutesBetweenPinRows(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesBetweenPinRows"),
	0,
	TEXT("Reflow: a user's reroute net (reroutes joined to each other) whose pins sit on several rows first tries a ")
		TEXT("free grid row between its top and bottom pin rows, half a cell clear of the nodes it passes. 0 (default): ")
			TEXT("only rows below its pins (above for Target values).")
);
TAutoConsoleVariable<int32> CVarAuthoredReroutesTryOtherSide(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesTryOtherSide"),
	0,
	TEXT("Reflow: a user's reroute net whose lanes on its usual side (below; above for Target values) all leave wires ")
		TEXT("under nodes also tries the other side, and takes it only with fewer such wires. 0 (default): usual side only.")
);

TAutoConsoleVariable<int32> CVarSharedInputUnderBranchNode(
	TEXT("GraphFormatter.Experiment.SharedInputUnderBranchNode"),
	0,
	TEXT("Reflow: an input read on two or more branch paths of one Branch or Sequence, and not on that node's own path, ")
		TEXT("stacks under that node instead of its first reader, so its wires run forward into every path. 0 (default): ")
			TEXT("it stacks under its first reader.")
);

TAutoConsoleVariable<int32> CVarAuthoredReroutesMayGoAbove(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesMayGoAbove"),
	0,
	TEXT("Reflow: a user's chain of data reroutes also tries the lanes above its ends and takes one when it crosses ")
		TEXT("fewer wires, or as many with less travel (GeneratedLanesMayGoAbove = FewerCrossings for user reroutes). 0 ")
			TEXT("(default): below.")
);

TAutoConsoleVariable<int32> CVarAuthoredReroutesAvoidOtherBranchPaths(
	TEXT("GraphFormatter.Experiment.AuthoredReroutesAvoidOtherBranchPaths"),
	0,
	TEXT("Reflow: a user reroute lane whose wire would pass through the rows of a branch path that holds neither of ")
		TEXT("its ends moves to the nearest clear lane that passes through none; else it stays. 0 (default): off.")
);

TAutoConsoleVariable<int32> CVarEndNodeStepsSkipWireRows(
	TEXT("GraphFormatter.Experiment.EndNodeStepsSkipWireRows"),
	0,
	TEXT("Reflow: the .graph-format rule EndNodesOnPinRows is skipped when an end node would sit on another end node's wire row, so no wire ")
		TEXT("passes under an end node. 0 (default): it runs whenever no node box lands on another node.")
);

TAutoConsoleVariable<int32> CVarUnwiredGroupsShareRow(
	TEXT("GraphFormatter.Experiment.UnwiredGroupsShareRow"),
	0,
	TEXT("Reflow: event groups that follow each other and hold only nodes with no wire share one row, left to right. ")
		TEXT("0 (default): each starts its own row band, EventGroupGridCells apart.")
);
TAutoConsoleVariable<FString> CVarGeneratedLanesMayGoAbove(
	TEXT("GraphFormatter.Experiment.GeneratedLanesMayGoAbove"),
	TEXT("Off"),
	TEXT("Reflow lanes: a new lane for a wire into a pin other than Target also tries the rows above its ends. ")
		TEXT("LessTravel: the upper row wins when it needs less travel up and down and passes no more wired pins on the ")
			TEXT("wire's two nodes. FewerCrossings: the upper row wins when it crosses fewer wires, or as many with less ")
				TEXT("travel. Off (default): such lanes run below their ends. Numbers 0-2 also work.")
);

TAutoConsoleVariable<int32> CVarPreserveLayoutKeepsCommentEdges(
	TEXT("GraphFormatter.Experiment.PreserveLayoutKeepsCommentEdges"),
	0,
	TEXT("Preserve layout: a comment whose members all belong to one event group moves with the group, and each side ")
		TEXT("is the tighter of the user's edge and the padded edge, grown only as far as its members need. 0 (default): ")
			TEXT("the box is fitted around its members with full comment padding, which can overlap a box drawn close by.")
);

TAutoConsoleVariable<int32> CVarUnreadInputNeedsClearStack(
	TEXT("GraphFormatter.Experiment.UnreadInputNeedsClearStack"),
	0,
	TEXT("Layout: an input node that no placed node reads (an unread value, a loop of data nodes) is placed where ")
		TEXT("its whole stack of inputs is clear of other nodes. 0 (default): only its own box is checked.")
);

TAutoConsoleVariable<int32> CVarRerouteExecMergeInputs(
	TEXT("GraphFormatter.Experiment.RerouteExecMergeInputs"),
	0,
	TEXT("Routing: an exec wire into an input that other wires also reach (a merge) may get reroutes; the other links stay. 0 (default): only inputs with one link are routed.")
);

TAutoConsoleVariable<int32> CVarCrossingWeaveDistance(
	TEXT("GraphFormatter.Experiment.CrossingWeaveDistance"),
	0,
	TEXT("Readability: two drawn wires that cross several times while they stay within this many units of each other (weaving) count only the crossings that change their order. Hits along the first wire form one group while every point of it between two hits lies this near the other wire; a group of k hits counts k mod 2. 0 (default): every crossing counts.")
);

TAutoConsoleVariable<int32> CVarRetryLanesUntilStable(
	TEXT("GraphFormatter.Experiment.RetryLanesUntilStable"),
	0,
	TEXT("Reflow: a wire that found no lane tries again after the other wires took theirs, until a pass adds no lane, ")
		TEXT("as a second format would. 0 (default): one pass.")
);

TAutoConsoleVariable<float> CVarBackwardExecGrowthAllowanceCells(
	TEXT("GraphFormatter.Experiment.BackwardExecGrowthAllowanceCells"),
	0.0f,
	TEXT(
		"A layout step may lengthen wires that already run backward by up to this many layout cells when it adds no "
		"backward wire and removes a gap narrower than one cell. 0 (default): no backward wire may grow."
	)
);
}
}
