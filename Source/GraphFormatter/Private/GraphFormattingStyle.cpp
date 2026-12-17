/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormattingStyle.h"

#include "EdGraph/EdGraph.h"
#include "Formatter.h"
#include "FormatterLog.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditor.h"
#include "GraphFormatterChoices.h"
#include "HAL/IConsoleManager.h"
#include "Internationalization/Regex.h"
#include "K2/K2LayoutCore.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"

namespace GraphFormatter
{
namespace
{
constexpr int32 SupportedStyleVersion = 1;
constexpr TCHAR StyleFileName[] = TEXT(".graph-format");

constexpr FGraphNamedChoice BranchPathPackingChoices[] = {
	{ TEXT("Columns"),         2 },
	{ TEXT("ColumnsAndWires"), 1 },
	{ TEXT("WholePath"),       0 },
};
constexpr FGraphNamedChoice LaneBundleChoices[] = {
	{ TEXT("Off"),           0 },
	{ TEXT("Together"),      1 },
	{ TEXT("TogetherBelow"), 2 },
};
constexpr FGraphNamedChoice ReservedRowChoices[] = {
	{ TEXT("Off"),      0 },
	{ TEXT("On"),       1 },
	{ TEXT("RowsOnly"), 2 },
};
constexpr FGraphNamedChoice EventGroupAlignmentChoices[] = {
	{ TEXT("Off"),       static_cast<int32>(EGraphEventGroupAlignment::Off)       },
	{ TEXT("GroupTop"),  static_cast<int32>(EGraphEventGroupAlignment::GroupTop)  },
	{ TEXT("EventNode"), static_cast<int32>(EGraphEventGroupAlignment::EventNode) },
	{ TEXT("false"),     static_cast<int32>(EGraphEventGroupAlignment::Off)       },
	{ TEXT("true"),      static_cast<int32>(EGraphEventGroupAlignment::GroupTop)  },
};
constexpr FGraphNamedChoice WireDrawingChoices[] = {
	{ TEXT("Editor"),   static_cast<int32>(EGraphWireDrawing::Editor)   },
	{ TEXT("Straight"), static_cast<int32>(EGraphWireDrawing::Straight) },
};
constexpr FGraphNamedChoice GenericAlgorithmChoices[] = {
	{ TEXT("FastAndSimpleMedian"), static_cast<int32>(EGraphFormatterPositioningAlgorithm::EFastAndSimpleMethodMedian) },
	{ TEXT("FastAndSimpleTop"),    static_cast<int32>(EGraphFormatterPositioningAlgorithm::EFastAndSimpleMethodTop)    },
	{ TEXT("EvenlyInLayer"),       static_cast<int32>(EGraphFormatterPositioningAlgorithm::EEvenlyInLayer)             },
	{ TEXT("LayerSweep"),          static_cast<int32>(EGraphFormatterPositioningAlgorithm::ELayerSweep)                },
};

struct FRuleInfo
{
	const TCHAR* Name;
	const TCHAR* Help;
};
constexpr FRuleInfo DocumentedRules[] = {
	{ TEXT("LayoutMode"),
     TEXT("CanonicalReflow rebuilds each event group from its wiring; PreserveHumanLayout keeps each group where the user put it.")                                               },
	{ TEXT("PreserveLayoutMethod"),
     TEXT(
		  "With PreserveHumanLayout. RebuildEachGroup: each group is laid out by the CanonicalReflow rules and moved "
		  "as one "
		  "block to where it was; it keeps its drawing unless that removes an overlap, backward exec wire, bent main "
		  "wire "
		  "or wire under a node and adds no crossing. MinimalMoves: the earlier layout, which repairs with small node "
		  "moves."
	  )																																										   },
	{ TEXT("CellSize"),
     TEXT("Graph units in one layout cell, the unit of every ...Cells key; rounded up to a whole major grid square.")                                                             },
	{ TEXT("ColumnGap"),						 TEXT("Graph units of free space between two execution columns; at least one cell.")                                              },
	{ TEXT("DataNodeGapCells"),
     TEXT("Free cells between neighbouring data nodes (nodes with no exec pins), across and down.")                                                                               },
	{ TEXT("GridSnap"),
     TEXT(
		  "KeepExecPinsInLine: columns and the first node of each straight exec chain snap to the grid, the other "
		  "nodes "
		  "keep their exec pins in line; EveryNode: every node snaps, so exec wires may bend a little."
	  )																																										   },
	{ TEXT("EventGroupOrder"),
     TEXT("Lifecycle: event groups (an event or function and the nodes it reaches) run top to bottom in EntryOrder bands; Authored: in the user's order.")                        },
	{ TEXT("EventGroupGridCells"),
     TEXT("Event groups start on rows this many cells apart, counted from the first group's top.")                                                                                },
	{ TEXT("EventGroupMinGapCells"),
     TEXT("Least free cells between two event groups: the next group starts on the first EventGroupGridCells row this far below. 0: a fixed EventGroupGridCells gap.")            },
	{ TEXT("AlignEventGroupBounds"),
	     TEXT("Off: event groups are not aligned to the cell grid; GroupTop: the top-left corner of each event group, data nodes included, sits on the cell grid; EventNode: the event node itself sits on the cell grid and the group top edge may sit above it. false and true are accepted as Off and GroupTop.") },
	{ TEXT("DocumentOrigin"),
     TEXT("GraphOrigin: a whole-graph format starts at (0, 0); AuthoredFirstRoot: where the first event was.")                                                                    },
	{ TEXT("EventGroupDataFlow"),
     TEXT("ShiftRight: a group that reads a value from another group moves right of it; Ignore: groups share one left edge.")                                                     },
	{ TEXT("BoundEventColumn"),
     TEXT("Origin: an event bound by a Bind node starts in the first column like the others; BeforeBinder: it ends one cell left of its Bind node.")                              },
	{ TEXT("BoundEventOrder"),
     TEXT("AfterBinder: an event bound by a Bind node in another group comes right after that group; EntryOrder: it keeps its EntryOrder place.")                                 },
	{ TEXT("InputLayout"),
     TEXT("StackBelowReader: inputs stack below the node that reads them, in pin order; AboveAndBelow: inputs above and below it.")                                               },
	{ TEXT("BranchPathGapCells"),
     TEXT("Free cells above each branch path (the nodes after an extra Branch, Sequence or loop output, on rows below the main line).")                                           },
	{ TEXT("BranchPathClearsOverlapsOnly"),
     TEXT("true: a branch path moves down only far enough to clear the nodes in its own columns, not the whole path it branches from.")                                           },
	{ TEXT("BranchPathPacking"),
     TEXT(
		  "Columns: a branch path clears the paths above it column by column (nodes, wire points); ColumnsAndWires: "
		  "also their straight wires; WholePath: its top clears the lowest node above it."
	  )																																										   },
	{ TEXT("JoinedNodesOnMainLineSide"),
     TEXT("true: a node that two branch paths both lead into, and the wires into it, sit on the main-line side of the paths it passes.")                                          },
	{ TEXT("UnwiredExecInputBesideReader"),
     TEXT("true: a node with an unwired exec input sits one column before its exec reader, not in the first column.")                                                             },
	{ TEXT("EndNodesOnPinRows"),
     TEXT("true: when 3 or more exec outputs of a node each lead to one end node (no exec output, such as Return), each end node sits on its pin's row.")                         },
	{ TEXT("CommentPadding"),                    TEXT("Graph units between a comment's edge and the nodes in it.")                                                                },
	{ TEXT("NestedCommentsGrowParents"),
     TEXT("true: a nested comment is sized before its parent, so the parent keeps its padding around it.")                                                                        },
	{ TEXT("CommentSplitSkipsRerouteOnlyParts"),
     TEXT("true: when a comment's nodes end up apart and the comment splits, a part that holds only reroutes makes no new comment.")                                              },
	{ TEXT("AuthoredRerouteStaysInComment"),
     TEXT("true: a user reroute whose wire ends are all in one comment stays inside that comment.")                                                                               },
	{ TEXT("RequireStableResult"),
     TEXT("true: a Canonical Reflow result is applied only if formatting it again in memory changes nothing.")                                                                    },
	{ TEXT("CrossingReductionSweeps"),
     TEXT("Passes (1-32) that reorder the nodes of an event group to reduce wire crossings; more passes can remove more crossings and take longer.")                              },
	{ TEXT("WorkBudgetPerPass"),
     TEXT(
		  "Most work steps (1000-100000000) one layout check or wire-routing pass may take; what it cannot finish "
		  "stays "
		  "as it was, for example a wire stays direct. A count, not a time, so every machine gets the same result."
	  )																																										   },
	{ TEXT("RouteWiresOnFormat"),                TEXT("true: Format Graph also routes wires, adding reroute nodes.")                                                              },
	{ TEXT("RouteDataWires"),
     TEXT("true: routing also takes data wires that pass under a node, run backward, or span LongDataWireColumns; false: exec wires only.")                                       },
	{ TEXT("LongDataWireColumns"),
     TEXT("With RouteDataWires: a data wire that spans this many execution columns or more is routed even when nothing blocks it.")                                               },
	{ TEXT("ReplaceAuthoredReroutes"),
     TEXT("true: a routed format replaces user data reroutes by direct links, then adds its own; reroutes with a comment or a snapped pin and exec reroutes stay.")               },
	{ TEXT("ObstacleClearance"),                 TEXT("Graph units a routed wire keeps from the nodes it passes.")                                                                },
	{ TEXT("RouteSearchStep"),                   TEXT("Graph units between the rows and columns the wire router tries.")                                                          },
	{ TEXT("WireModel"),
     TEXT("Straight: crossings and wires under nodes are judged on straight lines through reroute centres; Spline: on the drawn curve. Drawing does not change.")                 },
	{ TEXT("WireDrawing"),
     TEXT("Editor: Unreal draws its usual curves; Straight: the plugin draws Blueprint wires as straight lines. Drawing only; layout does not change.")                           },
	{ TEXT("ColumnReroutes"),
     TEXT("true: a routed wire gets a reroute at the input and output edge of every column it passes.")                                                                           },
	{ TEXT("MaxReroutesPerWire"),                TEXT("Most reroute nodes (1-64) the formatter adds to one wire.")                                                                },
	{ TEXT("LaneRowSpacing"),
     TEXT("Graph units (above 0, at most 1024 like every graph-unit key) between rows of generated lanes (the rows rerouted wires run on), snapped to the grid; Cell: one cell.") },
	{ TEXT("LaneMaxDistanceCells"),
     TEXT("Cells (0-256) a new lane's row may lie above or below the wire's ends, else the wire stays direct. 0: the built-in lane search limit of 256 cells.")                   },
	{ TEXT("LaneReroutes"),
     TEXT("Branches: a lane keeps reroutes where it starts, where readers leave it and before its last reader; ColumnEdges: on every column edge.")                               },
	{ TEXT("LaneBranchReroute"),
     TEXT("Where a reader leaves a shared lane: PreviousExit (the previous column's output edge) or NextEntry (its own column's input edge).")                                    },
	{ TEXT("LaneEndsAtPreviousColumn"),
     TEXT("true, with LaneReroutes = Branches and LaneBranchReroute = PreviousExit: a lane's last reroute sits on the column edge before its reader.")                            },
	{ TEXT("WiresFromOnePinShareLane"),
     TEXT("true: data wires from one output pin into one event group that each need a lane share one lane.")                                                                      },
	{ TEXT("SharedLaneSingleSide"),
     TEXT("true: a shared lane that feeds a Target pin and other pins runs on one side (above for a Target pin), not one lane per side.")                                         },
	{ TEXT("LaneClearsOnlyNearReroutes"),
     TEXT("true: a new lane's row keeps one cell clear only of nodes near its own reroutes, not of every node between the pins.")                                                 },
	{ TEXT("LaneClimbsToUpperReaders"),
     TEXT("true: a new lane whose readers all lie above its output pin first tries the rows between them, so the wire climbs without dipping.")                                   },
	{ TEXT("LaneBundlesFromOneNode"),
     TEXT("Lanes from one node to the same reader node: Off (each picks its side), Together (adjacent rows, may climb), TogetherBelow (adjacent rows below).")                    },
	{ TEXT("ReserveRowsForDataWires"),
     TEXT(
		  "CanonicalReflow. On: node placement keeps an empty row for each long data wire and its lane tries that row "
		  "first; RowsOnly: rows kept, lanes search as with Off; Off: no rows kept."
	  )																																										   },
	{ TEXT("NearMissWireTakesLane"),
     TEXT("true, with WireModel = Straight: a wire that passes within ObstacleClearance of a node takes a lane.")                                                                 },
	{ TEXT("LaneEndsWithCornerReroute"),
     TEXT("true, with WireModel = Straight: when a lane's last piece would cut a node, the wire climbs to a corner reroute at the reader pin's height.")                          },
	{ TEXT("CornerClimbInColumnGap"),
     TEXT("true, with LaneEndsWithCornerReroute: when no climb beside the reader is clear, it may rise in a gap between columns.")                                                },
	{ TEXT("EntryOrder"),
     TEXT("One line per band, top to bottom: a case-insensitive regex on \"Kind:Name\" (Function, Event, CustomEvent, Other); * holds the rest.")                                 },
	{ TEXT("GenericAlgorithm"),
     TEXT(
		  "Generic layout (graphs that are not Blueprints, and Blueprint selections the Blueprint layout cannot take), "
		  "left-to-right graphs: FastAndSimpleMedian or FastAndSimpleTop (Brandes-Koepf placement), EvenlyInLayer "
		  "(equal "
		  "gaps), LayerSweep (priority placement). Top-down graphs such as Behavior Trees always use FastAndSimple."
	  )																																										   },
	{ TEXT("GenericLayerGap"),
     TEXT("Generic layout: graph units between two layers (columns; rows in top-down graphs). Place Block also leaves this gap.")                                                 },
	{ TEXT("GenericNodeGap"),                    TEXT("Generic layout: graph units between two nodes in one layer.")                                                              },
	{ TEXT("GenericCommentPadding"),             TEXT("Generic layout: graph units between a comment's edge and its nodes.")                                                      },
	{ TEXT("GenericCrossingReductionSweeps"),
     TEXT("Generic layout: passes (0-100) that reorder the nodes of each layer to reduce wire crossings.")                                                                        },
	{ TEXT("GenericGroupBlueprintInputs"),
     TEXT("Generic layout of a Blueprint graph: true lays out each exec node with its data inputs as one group.")                                                                 },
	{ TEXT("GenericInputGroupSpacingScale"),
     TEXT("With GenericGroupBlueprintInputs: the layer and node gaps inside a group are multiplied by this (above 0, at most 10).")                                               },
	{ TEXT("DisableFormat"),                     TEXT("true: graphs in this folder and below are not formatted.")                                                                 },
};

[[nodiscard]]
FString CanonicalRuleName(const FString& Key)
{
	for (const FRuleInfo& Rule : DocumentedRules)
	{
		if (Key.Equals(Rule.Name, ESearchCase::IgnoreCase)) { return Rule.Name; }
	}
	return Key;
}

struct FFileParseState
{
	FString Path;
	TOptional<int32> Version;
	bool bEntryOrderReplaced{ false };
	TMap<FString, int32> FirstLines;
};

enum class ERuleLineKind : uint8
{
	Rule,
	Blank,
};

enum class EStyleChainRole : uint8
{
	Child,
	Base,
};

constexpr int32 MaxCellCount = 64;
constexpr int32 MaxGraphUnits = 1024;
// WHY: K2 FRerouteLanePlanner::MaximumLaneSteps searches 256 cells when LaneMaxDistanceCells is 0; a larger value would search farther than "no limit".
constexpr int32 MaxLaneSearchCells = 256;
constexpr TCHAR ListRuleName[] = TEXT("EntryOrder");
constexpr TCHAR CatchAllPattern[] = TEXT("*");

enum class ERuleOutcome : uint8
{
	Recorded,
	NotRecorded,
	InvalidValue,
};

struct FRuleLine
{
	const FString& Value;
	int32 LineNumber{ 0 };
};

[[nodiscard]]
TOptional<bool> ParseChoice(const FString& Value, const TCHAR* TrueName, const TCHAR* FalseName)
{
	if (Value.Equals(TrueName, ESearchCase::IgnoreCase)) { return true; }
	if (Value.Equals(FalseName, ESearchCase::IgnoreCase)) { return false; }
	return {};
}

[[nodiscard]]
TOptional<bool> ParseBoolean(const FString& Value)
{ return ParseChoice(Value, TEXT("true"), TEXT("false")); }

[[nodiscard]]
TOptional<int32> ParseInteger(const FString& Value, const int32 Minimum, const int32 Maximum)
{
	const TOptional<int32> Parsed = ParseWholeNumber(Value);
	if (!Parsed.IsSet() || Parsed.GetValue() < Minimum || Parsed.GetValue() > Maximum) { return {}; }
	return Parsed;
}

[[nodiscard]]
TOptional<double> ParseAsciiDecimal(const FString& Value)
{
	const FStringView Unsigned = Value.StartsWith(TEXT("-")) || Value.StartsWith(TEXT("+"))
								   ? FStringView(Value).RightChop(1)
								   : FStringView(Value);
	int32 Digits = 0;
	int32 Points = 0;
	for (const TCHAR Character : Unsigned)
	{
		const bool bAsciiDigit = Character >= TEXT('0') && Character <= TEXT('9');
		if (!bAsciiDigit && Character != TEXT('.')) { return {}; }
		Digits += bAsciiDigit ? 1 : 0;
		Points += bAsciiDigit ? 0 : 1;
	}
	const bool bDecimal = Digits > 0 && Points <= 1;
	if (!bDecimal) { return {}; }
	return FCString::Atod(*Value);
}

[[nodiscard]]
TOptional<double> ParseDecimalAbove(const FString& Value, const double ExclusiveMinimum, const double Maximum)
{
	const TOptional<double> Parsed = ParseAsciiDecimal(Value);
	const bool bInRange = Parsed.IsSet() && Parsed.GetValue() > ExclusiveMinimum && Parsed.GetValue() <= Maximum;
	if (!bInRange) { return {}; }
	return Parsed;
}

[[nodiscard]]
TOptional<double> ParseLaneRowSpacing(const FString& Value)
{
	if (Value.Equals(TEXT("Cell"), ESearchCase::IgnoreCase)) { return 0.0; }
	return ParseDecimalAbove(Value, 0.0, static_cast<double>(MaxGraphUnits));
}

template<typename ValueType>
[[nodiscard]]
ERuleOutcome Store(const TOptional<ValueType>& Parsed, ValueType& Field)
{
	if (!Parsed.IsSet()) { return ERuleOutcome::InvalidValue; }
	Field = Parsed.GetValue();
	return ERuleOutcome::Recorded;
}

[[nodiscard]]
FString DescribeLocation(const FFileParseState& File, const int32 LineNumber)
{ return LineNumber > 0 ? FString::Printf(TEXT("%s:%d"), *File.Path, LineNumber) : File.Path; }

void AddInvalidValue(
	FGraphFormattingStyle& Style, const FFileParseState& File, const int32 LineNumber, const FString& Key, const FString& Value
)
{
	Style.bIsValid = false;
	Style.Diagnostics.Add(
		FString::Printf(TEXT("%s has invalid value '%s' for '%s'."), *DescribeLocation(File, LineNumber), *Value, *Key)
	);
}

void AddUnknownRule(FGraphFormattingStyle& Style, const FFileParseState& File, const int32 LineNumber, const FString& Key)
{
	Style.bIsValid = false;
	Style.Diagnostics.Add(FString::Printf(TEXT("%s has unknown rule '%s'."), *DescribeLocation(File, LineNumber), *Key));
}

struct FFlagRule
{
	const TCHAR* Name;
	bool FGraphFormattingStyle::* Field;
	const TCHAR* TrueName;
	const TCHAR* FalseName;
};

[[nodiscard]]
constexpr FFlagRule TrueFalseRule(const TCHAR* Name, bool FGraphFormattingStyle::* Field)
{ return FFlagRule{ Name, Field, TEXT("true"), TEXT("false") }; }

constexpr FFlagRule FlagRules[] = {
	{ TEXT("PreserveLayoutMethod"),
     &FGraphFormattingStyle::bPreserveRebuildsEachGroup,
     TEXT("RebuildEachGroup"),
     TEXT("MinimalMoves")																														 },
	{ TEXT("GridSnap"),             &FGraphFormattingStyle::bKeepExecPinsInLine,            TEXT("KeepExecPinsInLine"), TEXT("EveryNode")         },
	{ TEXT("EventGroupOrder"),      &FGraphFormattingStyle::bLifecycleEventGroupOrder,      TEXT("Lifecycle"),          TEXT("Authored")          },
	{ TEXT("EventGroupDataFlow"),   &FGraphFormattingStyle::bEventGroupDataFlowShiftsRight, TEXT("ShiftRight"),         TEXT("Ignore")            },
	{ TEXT("DocumentOrigin"),       &FGraphFormattingStyle::bStartAtGraphOrigin,            TEXT("GraphOrigin"),        TEXT("AuthoredFirstRoot") },
	{ TEXT("BoundEventColumn"),     &FGraphFormattingStyle::bBoundEventsBeforeBinder,       TEXT("BeforeBinder"),       TEXT("Origin")            },
	{ TEXT("BoundEventOrder"),      &FGraphFormattingStyle::bBoundEventsFollowBinder,       TEXT("AfterBinder"),        TEXT("EntryOrder")        },
	{ TEXT("InputLayout"),          &FGraphFormattingStyle::bStackInputsBelowReader,        TEXT("StackBelowReader"),   TEXT("AboveAndBelow")     },
	TrueFalseRule(TEXT("BranchPathClearsOverlapsOnly"), &FGraphFormattingStyle::bBranchPathClearsOverlapsOnly),
	TrueFalseRule(TEXT("JoinedNodesOnMainLineSide"), &FGraphFormattingStyle::bJoinedNodesOnMainLineSide),
	TrueFalseRule(TEXT("UnwiredExecInputBesideReader"), &FGraphFormattingStyle::bUnwiredExecInputBesideReader),
	TrueFalseRule(TEXT("EndNodesOnPinRows"), &FGraphFormattingStyle::bEndNodesOnPinRows),
	TrueFalseRule(TEXT("NestedCommentsGrowParents"), &FGraphFormattingStyle::bNestedCommentsGrowParents),
	TrueFalseRule(TEXT("CommentSplitSkipsRerouteOnlyParts"), &FGraphFormattingStyle::bCommentSplitSkipsRerouteOnlyParts),
	TrueFalseRule(TEXT("AuthoredRerouteStaysInComment"), &FGraphFormattingStyle::bAuthoredRerouteStaysInComment),
	TrueFalseRule(TEXT("RequireStableResult"), &FGraphFormattingStyle::bRequireStableResult),
	TrueFalseRule(TEXT("RouteWiresOnFormat"), &FGraphFormattingStyle::bRouteWiresOnFormat),
	TrueFalseRule(TEXT("RouteDataWires"), &FGraphFormattingStyle::bRouteDataWires),
	TrueFalseRule(TEXT("ReplaceAuthoredReroutes"), &FGraphFormattingStyle::bReplaceAuthoredReroutes),
	{ TEXT("WireModel"),            &FGraphFormattingStyle::bStraightWireModel,             TEXT("Straight"),           TEXT("Spline")            },
	TrueFalseRule(TEXT("ColumnReroutes"), &FGraphFormattingStyle::bColumnReroutes),
	{ TEXT("LaneReroutes"),         &FGraphFormattingStyle::bLaneReroutesAtBranches,        TEXT("Branches"),           TEXT("ColumnEdges")       },
	{ TEXT("LaneBranchReroute"),
     &FGraphFormattingStyle::bLaneBranchRerouteAtPreviousExit,
     TEXT("PreviousExit"),
     TEXT("NextEntry")																															},
	TrueFalseRule(TEXT("LaneEndsAtPreviousColumn"), &FGraphFormattingStyle::bLaneEndsAtPreviousColumn),
	TrueFalseRule(TEXT("WiresFromOnePinShareLane"), &FGraphFormattingStyle::bWiresFromOnePinShareLane),
	TrueFalseRule(TEXT("SharedLaneSingleSide"), &FGraphFormattingStyle::bSharedLaneSingleSide),
	TrueFalseRule(TEXT("LaneClearsOnlyNearReroutes"), &FGraphFormattingStyle::bLaneClearsOnlyNearReroutes),
	TrueFalseRule(TEXT("LaneClimbsToUpperReaders"), &FGraphFormattingStyle::bLaneClimbsToUpperReaders),
	TrueFalseRule(TEXT("NearMissWireTakesLane"), &FGraphFormattingStyle::bNearMissWireTakesLane),
	TrueFalseRule(TEXT("LaneEndsWithCornerReroute"), &FGraphFormattingStyle::bLaneEndsWithCornerReroute),
	TrueFalseRule(TEXT("CornerClimbInColumnGap"), &FGraphFormattingStyle::bCornerClimbInColumnGap),
	TrueFalseRule(TEXT("GenericGroupBlueprintInputs"), &FGraphFormattingStyle::bGenericGroupBlueprintInputs),
	TrueFalseRule(TEXT("DisableFormat"), &FGraphFormattingStyle::bDisableFormat),
};

struct FCountRule
{
	const TCHAR* Name;
	int32 FGraphFormattingStyle::* Field;
	int32 Minimum;
	int32 Maximum;
};

constexpr FCountRule CountRules[] = {
	{ TEXT("CellSize"),                       &FGraphFormattingStyle::CellSize,                       1,    MaxGraphUnits      },
	{ TEXT("ColumnGap"),                      &FGraphFormattingStyle::ColumnGap,                      0,    MaxGraphUnits      },
	{ TEXT("DataNodeGapCells"),               &FGraphFormattingStyle::DataNodeGapCells,               1,    MaxCellCount       },
	{ TEXT("EventGroupGridCells"),            &FGraphFormattingStyle::EventGroupGridCells,            1,    MaxCellCount       },
	{ TEXT("EventGroupMinGapCells"),          &FGraphFormattingStyle::EventGroupMinGapCells,          0,    MaxCellCount       },
	{ TEXT("BranchPathGapCells"),             &FGraphFormattingStyle::BranchPathGapCells,             0,    MaxCellCount       },
	{ TEXT("CommentPadding"),                 &FGraphFormattingStyle::CommentPadding,                 0,    MaxGraphUnits      },
	{ TEXT("CrossingReductionSweeps"),        &FGraphFormattingStyle::CrossingReductionSweeps,        1,    32                 },
	{ TEXT("WorkBudgetPerPass"),              &FGraphFormattingStyle::WorkBudgetPerPass,              1000, 100000000          },
	{ TEXT("LongDataWireColumns"),            &FGraphFormattingStyle::LongDataWireColumns,            1,    MaxCellCount       },
	{ TEXT("ObstacleClearance"),              &FGraphFormattingStyle::ObstacleClearance,              0,    MaxGraphUnits      },
	{ TEXT("RouteSearchStep"),                &FGraphFormattingStyle::RouteSearchStep,                1,    MaxGraphUnits      },
	{ TEXT("MaxReroutesPerWire"),             &FGraphFormattingStyle::MaxReroutesPerWire,             1,    MaxCellCount       },
	{ TEXT("LaneMaxDistanceCells"),           &FGraphFormattingStyle::LaneMaxDistanceCells,           0,    MaxLaneSearchCells },
	{ TEXT("GenericLayerGap"),                &FGraphFormattingStyle::GenericLayerGap,                0,    MaxGraphUnits      },
	{ TEXT("GenericNodeGap"),                 &FGraphFormattingStyle::GenericNodeGap,                 0,    MaxGraphUnits      },
	{ TEXT("GenericCommentPadding"),          &FGraphFormattingStyle::GenericCommentPadding,          1,    MaxGraphUnits      },
	{ TEXT("GenericCrossingReductionSweeps"), &FGraphFormattingStyle::GenericCrossingReductionSweeps, 0,    100                },
};

using FReadChoice = int32 (*)(const FGraphFormattingStyle& Style);
using FWriteChoice = void (*)(FGraphFormattingStyle& Style, int32 Value);

template<auto Field>
[[nodiscard]]
int32 ReadChoiceField(const FGraphFormattingStyle& Style)
{ return static_cast<int32>(Style.*Field); }

template<auto Field>
void WriteChoiceField(FGraphFormattingStyle& Style, const int32 Value)
{
	using FFieldType = std::remove_reference_t<decltype(Style.*Field)>;
	Style.*Field = static_cast<FFieldType>(Value);
}

struct FChoiceListRule
{
	const TCHAR* Name;
	const FGraphNamedChoice* Choices;
	int32 ChoiceCount;
	FReadChoice Read;
	FWriteChoice Write;

	[[nodiscard]]
	TConstArrayView<FGraphNamedChoice> ChoiceView() const
	{ return TConstArrayView<FGraphNamedChoice>(Choices, ChoiceCount); }
};

template<auto Field, int32 Count>
[[nodiscard]]
constexpr FChoiceListRule ChoiceListRule(const TCHAR* Name, const FGraphNamedChoice (&Choices)[Count])
{ return FChoiceListRule{ Name, Choices, Count, &ReadChoiceField<Field>, &WriteChoiceField<Field> }; }

constexpr FChoiceListRule ChoiceListRules[] = {
	ChoiceListRule<&FGraphFormattingStyle::BranchPathPacking>(TEXT("BranchPathPacking"), BranchPathPackingChoices),
	ChoiceListRule<&FGraphFormattingStyle::LaneBundlesFromOneNode>(TEXT("LaneBundlesFromOneNode"), LaneBundleChoices),
	ChoiceListRule<&FGraphFormattingStyle::ReserveRowsForDataWires>(TEXT("ReserveRowsForDataWires"), ReservedRowChoices),
	ChoiceListRule<&FGraphFormattingStyle::AlignEventGroupBounds>(TEXT("AlignEventGroupBounds"), EventGroupAlignmentChoices),
	ChoiceListRule<&FGraphFormattingStyle::WireDrawing>(TEXT("WireDrawing"), WireDrawingChoices),
	ChoiceListRule<&FGraphFormattingStyle::GenericAlgorithm>(TEXT("GenericAlgorithm"), GenericAlgorithmChoices),
};

[[nodiscard]]
ERuleOutcome ApplyChoiceList(const FChoiceListRule& Rule, const FString& Value, FGraphFormattingStyle& Style)
{
	const TOptional<int32> Parsed = FindChoiceByName(Value, Rule.ChoiceView());
	if (!Parsed.IsSet()) { return ERuleOutcome::InvalidValue; }
	Rule.Write(Style, Parsed.GetValue());
	return ERuleOutcome::Recorded;
}

[[nodiscard]]
ERuleOutcome ApplyVersion(const FRuleLine& Line, FGraphFormattingStyle&, FFileParseState& File)
{
	const TOptional<int32> Version = ParseWholeNumber(Line.Value);
	if (!Version.IsSet()) { return ERuleOutcome::InvalidValue; }
	File.Version = Version.GetValue();
	return ERuleOutcome::NotRecorded;
}

[[nodiscard]]
ERuleOutcome ApplyInheritParentConfig(const FRuleLine& Line, FGraphFormattingStyle&, FFileParseState&)
{ return ParseBoolean(Line.Value).IsSet() ? ERuleOutcome::NotRecorded : ERuleOutcome::InvalidValue; }

[[nodiscard]]
ERuleOutcome ApplyLayoutMode(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState&)
{
	const TOptional<bool> Canonical = ParseChoice(Line.Value, TEXT("CanonicalReflow"), TEXT("PreserveHumanLayout"));
	if (!Canonical.IsSet()) { return ERuleOutcome::InvalidValue; }
	Style.LayoutMode = Canonical.GetValue() ? EGraphFormatterK2LayoutMode::FullReflow
											: EGraphFormatterK2LayoutMode::PreserveHumanLayout;
	return ERuleOutcome::Recorded;
}

[[nodiscard]]
FString DescribeLayoutMode(const FGraphFormattingStyle& Style)
{
	return Style.LayoutMode == EGraphFormatterK2LayoutMode::FullReflow ? TEXT("CanonicalReflow")
																	   : TEXT("PreserveHumanLayout");
}

[[nodiscard]]
ERuleOutcome ApplyLaneRowSpacing(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState&)
{ return Store(ParseLaneRowSpacing(Line.Value), Style.LaneRowSpacing); }

[[nodiscard]]
FString DescribeLaneRowSpacing(const FGraphFormattingStyle& Style)
{ return Style.LaneRowSpacing > 0.0 ? FString::SanitizeFloat(Style.LaneRowSpacing, 0) : TEXT("Cell"); }

[[nodiscard]]
TOptional<FGraphEntryOrderRule> MakeEntryOrderRule(const FString& Pattern)
{
	if (Pattern.IsEmpty()) { return {}; }
	if (Pattern == CatchAllPattern) { return FGraphEntryOrderRule{ Pattern, true, {} }; }
	FRegexPattern Compiled(Pattern, ERegexPatternFlags::CaseInsensitive);
	// WHY: FRegexPattern reports no compile error; ICU gives a pattern it rejects no matcher, so the limits read INDEX_NONE.
	if (FRegexMatcher(Compiled, FString()).GetBeginLimit() == INDEX_NONE) { return {}; }
	return FGraphEntryOrderRule{ Pattern, false, MoveTemp(Compiled) };
}

[[nodiscard]]
ERuleOutcome ApplyEntryOrder(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState& File)
{
	TOptional<FGraphEntryOrderRule> Rule = MakeEntryOrderRule(Line.Value);
	if (!Rule.IsSet()) { return ERuleOutcome::InvalidValue; }
	if (!File.bEntryOrderReplaced)
	{
		Style.EntryOrder.Reset();
		File.bEntryOrderReplaced = true;
	}
	Style.EntryOrder.Add(MoveTemp(Rule.GetValue()));
	return ERuleOutcome::Recorded;
}

[[nodiscard]]
FString DescribeEntryOrder(const FGraphFormattingStyle& Style)
{
	if (Style.EntryOrder.IsEmpty()) { return TEXT("(built-in: Begin, Tick, events, End)"); }
	TArray<FString> Patterns;
	for (const FGraphEntryOrderRule& Rule : Style.EntryOrder)
	{
		Patterns.Add(Rule.Pattern);
	}
	return FString::Join(Patterns, TEXT("  "));
}

[[nodiscard]]
ERuleOutcome ApplyInputGroupSpacingScale(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState&)
{ return Store(ParseDecimalAbove(Line.Value, 0.0, 10.0), Style.GenericInputGroupSpacingScale); }

[[nodiscard]]
FString DescribeInputGroupSpacingScale(const FGraphFormattingStyle& Style)
{ return FString::SanitizeFloat(Style.GenericInputGroupSpacingScale); }

using FApplyRule = ERuleOutcome (*)(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState& File);
using FDescribeRule = FString (*)(const FGraphFormattingStyle& Style);

struct FSpecialRule
{
	const TCHAR* Name;
	FApplyRule Apply;
	FDescribeRule Describe;
};

constexpr FSpecialRule SpecialRules[] = {
	{ TEXT("Version"),					   &ApplyVersion,                nullptr                         },
	{ TEXT("InheritParentConfig"),           &ApplyInheritParentConfig,    nullptr                         },
	{ TEXT("LayoutMode"),                    &ApplyLayoutMode,             &DescribeLayoutMode             },

	{ TEXT("LaneRowSpacing"),                &ApplyLaneRowSpacing,         &DescribeLaneRowSpacing         },
	{ TEXT("EntryOrder"),                    &ApplyEntryOrder,             &DescribeEntryOrder             },
	{ TEXT("GenericInputGroupSpacingScale"), &ApplyInputGroupSpacingScale, &DescribeInputGroupSpacingScale },
};

template<typename RuleType, int32 Count>
[[nodiscard]]
const RuleType* FindRule(const RuleType (&Rules)[Count], const FString& Name)
{
	for (const RuleType& Rule : Rules)
	{
		if (Name.Equals(Rule.Name, ESearchCase::IgnoreCase)) { return &Rule; }
	}
	return nullptr;
}

[[nodiscard]]
TOptional<ERuleOutcome> ApplyKnownRule(
	const FString& Name, const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState& File
)
{
	if (const FFlagRule* Rule = FindRule(FlagRules, Name))
	{
		return Store(ParseChoice(Line.Value, Rule->TrueName, Rule->FalseName), Style.*(Rule->Field));
	}
	if (const FCountRule* Rule = FindRule(CountRules, Name))
	{
		return Store(ParseInteger(Line.Value, Rule->Minimum, Rule->Maximum), Style.*(Rule->Field));
	}
	if (const FChoiceListRule* Rule = FindRule(ChoiceListRules, Name))
	{
		return ApplyChoiceList(*Rule, Line.Value, Style);
	}
	if (const FSpecialRule* Rule = FindRule(SpecialRules, Name)) { return Rule->Apply(Line, Style, File); }
	return {};
}

[[nodiscard]]
FString DescribeKnownRule(const FString& Name, const FGraphFormattingStyle& Style)
{
	if (const FFlagRule* Rule = FindRule(FlagRules, Name))
	{
		return Style.*(Rule->Field) ? Rule->TrueName : Rule->FalseName;
	}
	if (const FCountRule* Rule = FindRule(CountRules, Name)) { return FString::FromInt(Style.*(Rule->Field)); }
	if (const FChoiceListRule* Rule = FindRule(ChoiceListRules, Name))
	{
		return NameOfChoice(Rule->ChoiceView(), Rule->Read(Style));
	}
	const FSpecialRule* Rule = FindRule(SpecialRules, Name);
	return Rule != nullptr && Rule->Describe != nullptr ? Rule->Describe(Style) : FString();
}

struct FRepeatedRule
{
	const FString& Key;
	int32 LineNumber{ 0 };
	int32 FirstLineNumber{ 0 };
};

void AddRepeatedRule(FGraphFormattingStyle& Style, const FFileParseState& File, const FRepeatedRule& Rule)
{
	Style.bIsValid = false;
	Style.Diagnostics.Add(
		FString::Printf(
			TEXT("%s repeats '%s', first set on line %d; a rule may be set once per file."),
			*DescribeLocation(File, Rule.LineNumber),
			*Rule.Key,
			Rule.FirstLineNumber
		)
	);
}

enum class ERuleRepeat : uint8
{
	First,
	Repeated,
};

[[nodiscard]]
ERuleRepeat NoteRuleLine(FGraphFormattingStyle& Style, FFileParseState& File, const FString& Key, const int32 LineNumber)
{
	const FString Name = CanonicalRuleName(Key);
	if (Name.Equals(ListRuleName, ESearchCase::IgnoreCase)) { return ERuleRepeat::First; }
	const int32* FirstLine = File.FirstLines.Find(Name);
	if (FirstLine == nullptr)
	{
		File.FirstLines.Add(Name, LineNumber);
		return ERuleRepeat::First;
	}
	AddRepeatedRule(Style, File, FRepeatedRule{ Key, LineNumber, *FirstLine });
	return ERuleRepeat::Repeated;
}

void ParseRule(FGraphFormattingStyle& Style, FFileParseState& File, const int32 LineNumber, const FString& Key, const FString& Value)
{
	if (NoteRuleLine(Style, File, Key, LineNumber) == ERuleRepeat::Repeated) { return; }
	const FString Name = CanonicalRuleName(Key);
	const TOptional<ERuleOutcome> Outcome = ApplyKnownRule(Name, FRuleLine{ Value, LineNumber }, Style, File);
	if (!Outcome.IsSet())
	{
		AddUnknownRule(Style, File, LineNumber, Key);
		return;
	}
	switch (Outcome.GetValue())
	{
		case ERuleOutcome::Recorded:
			Style.RuleSources.Add(Name, DescribeLocation(File, LineNumber));
			return;
		case ERuleOutcome::NotRecorded:
			return;
		case ERuleOutcome::InvalidValue:
			AddInvalidValue(Style, File, LineNumber, Key, Value);
			return;
	}
}

struct FKeyValueLine
{
	ERuleLineKind Kind = ERuleLineKind::Blank;
	FString Key;
	FString Value;
};

[[nodiscard]]
TOptional<FKeyValueLine> SplitRule(const FString& RawLine)
{
	const FString Line = RawLine.TrimStartAndEnd();
	if (Line.IsEmpty() || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT(";"))) { return FKeyValueLine{}; }
	FKeyValueLine Split;
	Split.Kind = ERuleLineKind::Rule;
	if (!Line.Split(TEXT("="), &Split.Key, &Split.Value)) { return {}; }
	Split.Key.TrimStartAndEndInline();
	Split.Value.TrimStartAndEndInline();
	return Split;
}

enum class EParentConfig : uint8
{
	Replace,
	Inherit,
};

[[nodiscard]]
EParentConfig ReadParentConfig(const FString& Contents)
{
	TArray<FString> Lines;
	Contents.ParseIntoArrayLines(Lines, false);
	for (const FString& Line : Lines)
	{
		const TOptional<FKeyValueLine> Split = SplitRule(Line);
		const bool bInheritLine = Split.IsSet() && Split->Kind != ERuleLineKind::Blank
							   && Split->Key.Equals(TEXT("InheritParentConfig"), ESearchCase::IgnoreCase);
		if (!bInheritLine) { continue; }
		const TOptional<bool> Inherit = ParseBoolean(Split->Value);
		if (Inherit.IsSet()) { return Inherit.GetValue() ? EParentConfig::Inherit : EParentConfig::Replace; }
	}
	return EParentConfig::Replace;
}

void ApplyRuleLines(FGraphFormattingStyle& Style, FFileParseState& File, const FString& Contents)
{
	TArray<FString> Lines;
	Contents.ParseIntoArrayLines(Lines, false);
	for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
	{
		const TOptional<FKeyValueLine> Split = SplitRule(Lines[LineIndex]);
		if (!Split.IsSet())
		{
			Style.bIsValid = false;
			Style.Diagnostics.Add(FString::Printf(TEXT("%s:%d must use 'Rule = Value' syntax."), *File.Path, LineIndex + 1));
			continue;
		}
		if (Split->Kind != ERuleLineKind::Blank) { ParseRule(Style, File, LineIndex + 1, Split->Key, Split->Value); }
	}
}

void CheckStyleVersion(FGraphFormattingStyle& Style, const FFileParseState& File, const EStyleChainRole ChainRole)
{
	if (!File.Version.IsSet())
	{
		if (ChainRole == EStyleChainRole::Child) { return; }
		Style.bIsValid = false;
		Style.Diagnostics.Add(
			FString::Printf(TEXT("%s sets no valid Version; this plugin supports version %d."), *File.Path, SupportedStyleVersion)
		);
		return;
	}
	if (File.Version.GetValue() == SupportedStyleVersion) { return; }
	Style.bIsValid = false;
	Style.Diagnostics.Add(
		FString::Printf(
			TEXT("%s uses style version %d; this plugin supports version %d."), *File.Path, File.Version.GetValue(), SupportedStyleVersion
		)
	);
}

void ApplyFile(FGraphFormattingStyle& Style, const FString& Path, const FString& Contents, const EStyleChainRole ChainRole)
{
	FFileParseState File;
	File.Path = Path;
	ApplyRuleLines(Style, File, Contents);
	CheckStyleVersion(Style, File, ChainRole);
	Style.AppliedFiles.Add(Path);
	Style.SourcePath = Path;
}

[[nodiscard]]
const TCHAR* EntryKindName(const EGraphEntryKind Kind)
{
	switch (Kind)
	{
		case EGraphEntryKind::Function:
			return TEXT("Function");
		case EGraphEntryKind::Event:
			return TEXT("Event");
		case EGraphEntryKind::CustomEvent:
			return TEXT("CustomEvent");
		case EGraphEntryKind::Other:
			return TEXT("Other");
		case EGraphEntryKind::None:
			break;
	}
	return TEXT("None");
}

[[nodiscard]]
K2Layout::EEntryPointKind ToLayoutKind(const EGraphEntryKind Kind)
{
	switch (Kind)
	{
		case EGraphEntryKind::Function:
			return K2Layout::EEntryPointKind::FunctionEntry;
		case EGraphEntryKind::Event:
			return K2Layout::EEntryPointKind::OverrideEvent;
		case EGraphEntryKind::CustomEvent:
			return K2Layout::EEntryPointKind::CustomEvent;
		case EGraphEntryKind::Other:
			return K2Layout::EEntryPointKind::Other;
		case EGraphEntryKind::None:
			break;
	}
	return K2Layout::EEntryPointKind::None;
}

struct FActiveRuleOverride
{
	uint64 Id{ 0 };
	FString Rules;
};

TArray<FActiveRuleOverride>& ActiveRuleOverrides()
{
	static TArray<FActiveRuleOverride> Overrides;
	return Overrides;
}

struct FStyleSourceRedirect
{
	uint64 Id{ 0 };
	FName CopyPackage;
	TOptional<FString> SourceDirectory;
};

TArray<FStyleSourceRedirect>& StyleSourceRedirects()
{
	static TArray<FStyleSourceRedirect> Redirects;
	return Redirects;
}

[[nodiscard]]
TOptional<FString> DirectoryOfPackage(const UPackage& Package)
{
	FString Filename;
	if (!FPackageName::TryConvertLongPackageNameToFilename(Package.GetName(), Filename)) { return {}; }
	return FPaths::GetPath(FPaths::ConvertRelativePathToFull(Filename));
}

[[nodiscard]]
const FStyleSourceRedirect* FindStyleSourceRedirect(const UPackage& Package)
{
	const TArray<FStyleSourceRedirect>& Redirects = StyleSourceRedirects();
	for (int32 Index = Redirects.Num() - 1; Index >= 0; --Index)
	{
		if (Redirects[Index].CopyPackage == Package.GetFName()) { return &Redirects[Index]; }
	}
	return nullptr;
}

[[nodiscard]]
TOptional<FString> StyleDirectoryOfGraph(const UEdGraph& Graph)
{
	const UPackage* Package = Graph.GetOutermost();
	if (Package == nullptr) { return {}; }
	if (const FStyleSourceRedirect* Redirect = FindStyleSourceRedirect(*Package)) { return Redirect->SourceDirectory; }
	return DirectoryOfPackage(*Package);
}

enum class EStyleFileRead : uint8
{
	Missing,
	Read,
	Unreadable,
};

struct FStyleFile
{
	FString Path;
	FString Contents;
};

struct FStyleChain
{
	TArray<FStyleFile> Files;
	TOptional<FString> UnreadablePath;
};

[[nodiscard]]
EStyleFileRead ReadStyleFile(FStyleFile& File)
{
	if (!FPaths::FileExists(File.Path)) { return EStyleFileRead::Missing; }
	return FFileHelper::LoadFileToString(File.Contents, *File.Path) ? EStyleFileRead::Read : EStyleFileRead::Unreadable;
}

[[nodiscard]]
FString NormalizedFullDirectory(const FString& Directory)
{
	FString Full = FPaths::ConvertRelativePathToFull(Directory);
	FPaths::NormalizeDirectoryName(Full);
	return Full;
}

[[nodiscard]]
TOptional<FString> ParentStyleDirectory(const FString& Current, const FString& Stop)
{
	if (FPaths::IsSamePath(Current, Stop)) { return {}; }
	FString Parent = FPaths::GetPath(Current);
	if (Parent.IsEmpty() || FPaths::IsSamePath(Parent, Current)) { return {}; }
	return Parent;
}

[[nodiscard]]
FStyleChain CollectStyleChain(FString Current, const FString& Stop)
{
	FStyleChain Chain;
	while (true)
	{
		FStyleFile File{ FPaths::Combine(Current, StyleFileName), FString() };
		const EStyleFileRead Read = ReadStyleFile(File);
		if (Read == EStyleFileRead::Unreadable)
		{
			Chain.UnreadablePath = MoveTemp(File.Path);
			return Chain;
		}
		const bool bInherits = Read == EStyleFileRead::Missing || ReadParentConfig(File.Contents) == EParentConfig::Inherit;
		if (Read == EStyleFileRead::Read) { Chain.Files.Add(MoveTemp(File)); }
		TOptional<FString> Parent = ParentStyleDirectory(Current, Stop);
		if (!bInherits || !Parent.IsSet()) { return Chain; }
		Current = MoveTemp(Parent.GetValue());
	}
}

void MarkStyleUnreadable(FGraphFormattingStyle& Style, const FString& Path)
{
	Style.bIsValid = false;
	Style.SourcePath = Path;
	Style.Diagnostics.Add(FString::Printf(TEXT("%s exists but could not be read; formatting is refused."), *Path));
}

void ApplyActiveRuleOverrides(FGraphFormattingStyle& Style)
{
	for (const FActiveRuleOverride& Override : ActiveRuleOverrides())
	{
		if (Override.Rules.IsEmpty()) { continue; }
		FFileParseState File;
		File.Path = TEXT("<rule override>");
		ApplyRuleLines(Style, File, Override.Rules);
		CheckStyleVersion(Style, File, EStyleChainRole::Child);
	}
}

[[nodiscard]]
TValueOrError<FStyleSettingsTarget, FString> ResolveContentFolder(const FString& ContentPath)
{
	FString Filename;
	if (!FPackageName::TryConvertLongPackageNameToFilename(ContentPath, Filename))
	{
		return MakeError(
			FString::Printf(TEXT("GraphFormatter.ShowSettings: '%s' is not a content path such as /Game/Blueprints."), *ContentPath)
		);
	}
	Filename = FPaths::ConvertRelativePathToFull(Filename);
	const FString Directory = FPaths::DirectoryExists(Filename) ? Filename : FPaths::GetPath(Filename);
	return MakeValue(FStyleSettingsTarget{ Directory, EStyleSettingsScope::Folder });
}
} // namespace

FGraphFormattingStyle::FScopedRuleOverride::FScopedRuleOverride(const FString& Rules)
{
	check(IsInGameThread());
	static uint64 NextId = 0;
	Id = ++NextId;
	ActiveRuleOverrides().Add(FActiveRuleOverride{ Id, Rules });
}

FGraphFormattingStyle::FScopedRuleOverride::~FScopedRuleOverride()
{
	check(IsInGameThread());
	ActiveRuleOverrides().RemoveAll([this](const FActiveRuleOverride& Override) { return Override.Id == Id; });
}

FGraphFormattingStyle FGraphFormattingStyle::Load()
{
	const FString ProjectDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	return LoadForDirectory(ProjectDirectory, ProjectDirectory);
}

FGraphFormattingStyle::FScopedStyleSource::FScopedStyleSource(const UEdGraph& Copy, const UEdGraph& Source)
{
	check(IsInGameThread());
	static uint64 NextId = 0;
	Id = ++NextId;
	const UPackage* CopyPackage = Copy.GetOutermost();
	StyleSourceRedirects().Add(
		FStyleSourceRedirect{ Id, CopyPackage != nullptr ? CopyPackage->GetFName() : NAME_None, StyleDirectoryOfGraph(Source) }
	);
}

FGraphFormattingStyle::FScopedStyleSource::~FScopedStyleSource()
{
	check(IsInGameThread());
	StyleSourceRedirects().RemoveAll([this](const FStyleSourceRedirect& Redirect) { return Redirect.Id == Id; });
}

FGraphFormattingStyle FGraphFormattingStyle::LoadForGraph(const UEdGraph& Graph)
{
	const FString ProjectDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	const TOptional<FString> Directory = StyleDirectoryOfGraph(Graph);
	return LoadForDirectory(Directory.IsSet() ? Directory.GetValue() : ProjectDirectory, ProjectDirectory);
}

FGraphFormattingStyle FGraphFormattingStyle::LoadForDirectory(const FString& Directory, const FString& StopDirectory)
{
	FGraphFormattingStyle Style;
	const FString Stop = NormalizedFullDirectory(StopDirectory);
	Style.SourcePath = FPaths::Combine(Stop, StyleFileName);
	const FString Start = NormalizedFullDirectory(Directory);
	const bool bInsideStop = FPaths::IsSamePath(Start, Stop) || FPaths::IsUnderDirectory(Start, Stop);

	const FStyleChain Chain = CollectStyleChain(bInsideStop ? Start : Stop, Stop);
	if (Chain.UnreadablePath.IsSet())
	{
		MarkStyleUnreadable(Style, Chain.UnreadablePath.GetValue());
		return Style;
	}
	if (Chain.Files.IsEmpty())
	{
		Style.Diagnostics.Add(
			FString::Printf(TEXT("No GraphFormatter style was found from %s upward; built-in defaults are in use."), *Directory)
		);
	}
	for (int32 Index = Chain.Files.Num() - 1; Index >= 0; --Index)
	{
		const EStyleChainRole ChainRole = Index == Chain.Files.Num() - 1 ? EStyleChainRole::Base : EStyleChainRole::Child;
		ApplyFile(Style, Chain.Files[Index].Path, Chain.Files[Index].Contents, ChainRole);
	}
	ApplyActiveRuleOverrides(Style);
	return Style;
}

void FGraphFormattingStyle::ApplyTo(UFormatterSettings& Settings) const
{
	Settings.PositioningAlgorithm = GenericAlgorithm;
	Settings.CommentBorder = GenericCommentPadding;
	Settings.HorizontalSpacing = GenericLayerGap;
	Settings.VerticalSpacing = GenericNodeGap;
	Settings.bEnableBlueprintParameterGroup = bGenericGroupBlueprintInputs;
	Settings.SpacingFactorOfParameterGroup = FVector2D(GenericInputGroupSpacingScale);
	Settings.MaxOrderingIterations = GenericCrossingReductionSweeps;
	Settings.bEnableHybridGridSnap = bKeepExecPinsInLine;
	Settings.K2LayoutCellSize = CellSize;
	Settings.K2OrderingSweeps = CrossingReductionSweeps;
	Settings.K2RoutingPlanningWorkBudget = WorkBudgetPerPass;
	Settings.K2HorizontalSpacing = ColumnGap;
	Settings.K2CommentPadding = CommentPadding;
	Settings.K2ObstacleClearance = ObstacleClearance;
	Settings.K2RoutingChannelSpacing = RouteSearchStep;
	Settings.K2MaxGeneratedKnots = MaxReroutesPerWire;
	Settings.K2LongDataWireRankThreshold = LongDataWireColumns;
	Settings.bRouteDataWires = bRouteDataWires;
}

TArray<FString> FGraphFormattingStyle::GetRuleNames()
{
	TArray<FString> Names;
	for (const FRuleInfo& Rule : DocumentedRules)
	{
		Names.Add(Rule.Name);
	}
	return Names;
}

FString FGraphFormattingStyle::DescribeRule(const FString& Key) const
{ return DescribeKnownRule(CanonicalRuleName(Key), *this); }

FString FGraphFormattingStyle::DescribeRules() const
{
	const FGraphFormattingStyle BuiltIn;
	TArray<FString> Lines;
	Lines.Add(
		FString::Printf(
			TEXT("GraphFormatter style: %s (%s). Files, farthest first: %s."),
			*SourcePath,
			bIsValid ? TEXT("valid") : TEXT("INVALID, formatting is refused"),
			AppliedFiles.IsEmpty() ? TEXT("none") : *FString::Join(AppliedFiles, TEXT(", "))
		)
	);
	for (const FString& Diagnostic : Diagnostics)
	{
		Lines.Add(FString::Printf(TEXT("  note: %s"), *Diagnostic));
	}
	for (const FRuleInfo& Rule : DocumentedRules)
	{
		const FString* Source = RuleSources.Find(Rule.Name);
		Lines.Add(
			FString::Printf(
				TEXT("  %s = %s  [from %s; default %s]  %s"),
				Rule.Name,
				*DescribeRule(Rule.Name),
				Source != nullptr ? **Source : TEXT("built-in default"),
				*BuiltIn.DescribeRule(Rule.Name),
				Rule.Help
			)
		);
	}
	return FString::Join(Lines, TEXT("\n"));
}

int32 FGraphFormattingStyle::ResolveEntryPriority(const EGraphEntryKind Kind, const FString& Name) const
{
	if (EntryOrder.IsEmpty()) { return K2Layout::ResolveEntryPointPriority(ToLayoutKind(Kind), Name); }

	constexpr int32 BandStep = 100;
	const FString Subject = FString::Printf(TEXT("%s:%s"), EntryKindName(Kind), *Name);
	int32 CatchAllBand = INDEX_NONE;
	for (int32 Band = 0; Band < EntryOrder.Num(); ++Band)
	{
		const FGraphEntryOrderRule& Rule = EntryOrder[Band];
		if (Rule.bCatchAll)
		{
			if (CatchAllBand == INDEX_NONE) { CatchAllBand = Band; }
			continue;
		}
		if (!Rule.Compiled.IsSet()) { continue; }
		FRegexMatcher Matcher(Rule.Compiled.GetValue(), Subject);
		if (Matcher.FindNext()) { return (Band + 1) * BandStep; }
	}
	return ((CatchAllBand != INDEX_NONE ? CatchAllBand : EntryOrder.Num()) + 1) * BandStep;
}

TValueOrError<FStyleSettingsTarget, FString> ChooseStyleSettingsTarget(
	const TConstArrayView<FString> Arguments, const TOptional<FString>& ActiveGraphDirectory, const FString& ProjectDirectory
)
{
	if (!Arguments.IsEmpty()) { return ResolveContentFolder(Arguments[0]); }
	if (ActiveGraphDirectory.IsSet())
	{
		return MakeValue(FStyleSettingsTarget{ ActiveGraphDirectory.GetValue(), EStyleSettingsScope::ActiveGraph });
	}
	return MakeValue(FStyleSettingsTarget{ ProjectDirectory, EStyleSettingsScope::ProjectDefaults });
}

FString DescribeStyleSettingsTarget(const FStyleSettingsTarget& Target)
{
	switch (Target.Scope)
	{
		case EStyleSettingsScope::Folder:
			return FString::Printf(TEXT("Settings for the folder %s."), *Target.Directory);
		case EStyleSettingsScope::ActiveGraph:
			return FString::Printf(TEXT("Settings for the active graph, folder %s."), *Target.Directory);
		case EStyleSettingsScope::ProjectDefaults:
			break;
	}
	return FString::Printf(TEXT("No graph editor is active: project defaults, folder %s."), *Target.Directory);
}

namespace
{
[[nodiscard]]
FString DescribeSetConsoleSwitches()
{
	TArray<FString> Lines;
	IConsoleManager::Get().ForEachConsoleObjectThatStartsWith(
		FConsoleObjectVisitor::CreateLambda(
			[&Lines](const TCHAR* Name, IConsoleObject* Object)
			{
				const IConsoleVariable* Variable = Object != nullptr ? Object->AsVariable() : nullptr;
				if (Variable == nullptr) { return; }
				const EConsoleVariableFlags SetBy =
					static_cast<EConsoleVariableFlags>(Variable->GetFlags() & ECVF_SetByMask);
				if (SetBy == ECVF_SetByConstructor) { return; }
				Lines.Add(FString::Printf(TEXT("  %s = %s"), Name, *Variable->GetString()));
			}
		),
		TEXT("GraphFormatter.")
	);
	Lines.Sort();
	Lines.Insert(
		Lines.IsEmpty()
			? TEXT("Console switches: every GraphFormatter.* switch has its default value.")
			: TEXT("Console switches set this session (trial code and debugging, not settings; a GraphFormatter.Experiment.* switch changes layout while it is set):"),
		0
	);
	return FString::Join(Lines, TEXT("\n"));
}

void LogEachLine(const FString& Text)
{
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines, false);
	for (const FString& Line : Lines)
	{
		UE_LOG(LogGraphFormatter, Display, TEXT("%s"), *Line);
	}
}

[[nodiscard]]
TOptional<FString> ActiveGraphStyleDirectory()
{
	if (!FSlateApplication::IsInitialized()) { return {}; }
	SGraphEditor* Editor = FFormatter::FindGraphEditorByCursor();
	if (Editor == nullptr) { Editor = FFormatter::FindGraphEditorForTopLevelWindow(); }
	const UEdGraph* Graph = Editor != nullptr ? Editor->GetCurrentGraph() : nullptr;
	if (Graph == nullptr) { return {}; }
	return StyleDirectoryOfGraph(*Graph);
}

void ShowSettings(const TArray<FString>& Arguments)
{
	const FString ProjectDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	const TOptional<FString> GraphDirectory = Arguments.IsEmpty() ? ActiveGraphStyleDirectory() : TOptional<FString>();
	const TValueOrError<FStyleSettingsTarget, FString> Target =
		ChooseStyleSettingsTarget(Arguments, GraphDirectory, ProjectDirectory);
	if (Target.HasError())
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("%s"), *Target.GetError());
		return;
	}
	const FGraphFormattingStyle Style =
		FGraphFormattingStyle::LoadForDirectory(Target.GetValue().Directory, ProjectDirectory);
	const FString Text = FString::Printf(
		TEXT("%s\n%s\n%s"), *DescribeStyleSettingsTarget(Target.GetValue()), *Style.DescribeRules(), *DescribeSetConsoleSwitches()
	);
	LogEachLine(Text);
}

FAutoConsoleCommand ShowSettingsCommand(
	TEXT("GraphFormatter.ShowSettings"),
	TEXT("Print every .graph-format key with its value in effect, where it was set, its default and one line of help, ")
		TEXT("then every GraphFormatter console switch that is set. With no argument it resolves the graph under the ")
			TEXT("cursor, else the graph in the active window, else the project defaults. [/Game/Folder]: resolve the style ")
				TEXT("for that folder instead."),
	FConsoleCommandWithArgsDelegate::CreateStatic(&ShowSettings)
);
} // namespace
} // namespace GraphFormatter
