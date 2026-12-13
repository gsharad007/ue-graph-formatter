/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormattingStyle.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/AnyOf.h"
#include "Algo/Count.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

namespace GraphFormatter::StyleRuleTests
{
struct FExpectedRule
{
	const TCHAR* Line;
	const TCHAR* Rule;
	const TCHAR* Described;
};

constexpr FExpectedRule EveryRuleAwayFromDefault[] = {
	{ TEXT("LayoutMode = PreserveHumanLayout"),          TEXT("LayoutMode"),                        TEXT("PreserveHumanLayout") },
	{ TEXT("PreserveLayoutMethod = MinimalMoves"),       TEXT("PreserveLayoutMethod"),              TEXT("MinimalMoves")        },
	{ TEXT("CellSize = 96"),							 TEXT("CellSize"),                          TEXT("96")                  },
	{ TEXT("ColumnGap = 0"),							 TEXT("ColumnGap"),                         TEXT("0")                   },
	{ TEXT("DataNodeGapCells = 3"),                      TEXT("DataNodeGapCells"),                  TEXT("3")                   },
	{ TEXT("GridSnap = EveryNode"),                      TEXT("GridSnap"),                          TEXT("EveryNode")           },
	{ TEXT("EventGroupOrder = Lifecycle"),               TEXT("EventGroupOrder"),                   TEXT("Lifecycle")           },
	{ TEXT("EventGroupGridCells = 7"),                   TEXT("EventGroupGridCells"),               TEXT("7")                   },
	{ TEXT("EventGroupMinGapCells = 2"),                 TEXT("EventGroupMinGapCells"),             TEXT("2")                   },
	{ TEXT("AlignEventGroupBounds = true"),              TEXT("AlignEventGroupBounds"),             TEXT("true")                },
	{ TEXT("DocumentOrigin = GraphOrigin"),              TEXT("DocumentOrigin"),                    TEXT("GraphOrigin")         },
	{ TEXT("EventGroupDataFlow = ShiftRight"),           TEXT("EventGroupDataFlow"),                TEXT("ShiftRight")          },
	{ TEXT("BoundEventColumn = BeforeBinder"),           TEXT("BoundEventColumn"),                  TEXT("BeforeBinder")        },
	{ TEXT("BoundEventOrder = EntryOrder"),              TEXT("BoundEventOrder"),                   TEXT("EntryOrder")          },
	{ TEXT("InputLayout = StackBelowReader"),            TEXT("InputLayout"),                       TEXT("StackBelowReader")    },
	{ TEXT("BranchPathGapCells = 5"),                    TEXT("BranchPathGapCells"),                TEXT("5")                   },
	{ TEXT("BranchPathClearsOverlapsOnly = false"),      TEXT("BranchPathClearsOverlapsOnly"),      TEXT("false")               },
	{ TEXT("BranchPathPacking = ColumnsAndWires"),       TEXT("BranchPathPacking"),                 TEXT("ColumnsAndWires")     },
	{ TEXT("JoinedNodesOnMainLineSide = FALSE"),         TEXT("JoinedNodesOnMainLineSide"),         TEXT("false")               },
	{ TEXT("UnwiredExecInputBesideReader = false"),      TEXT("UnwiredExecInputBesideReader"),      TEXT("false")               },
	{ TEXT("EndNodesOnPinRows = false"),                 TEXT("EndNodesOnPinRows"),                 TEXT("false")               },
	{ TEXT("CommentPadding = 1024"),                     TEXT("CommentPadding"),                    TEXT("1024")                },
	{ TEXT("NestedCommentsGrowParents = false"),         TEXT("NestedCommentsGrowParents"),         TEXT("false")               },
	{ TEXT("CommentSplitSkipsRerouteOnlyParts = false"), TEXT("CommentSplitSkipsRerouteOnlyParts"), TEXT("false")               },
	{ TEXT("AuthoredRerouteStaysInComment = false"),     TEXT("AuthoredRerouteStaysInComment"),     TEXT("false")               },
	{ TEXT("RequireStableResult = false"),               TEXT("RequireStableResult"),               TEXT("false")               },
	{ TEXT("CrossingReductionSweeps = 32"),              TEXT("CrossingReductionSweeps"),           TEXT("32")                  },
	{ TEXT("WorkBudgetPerPass = 1000"),                  TEXT("WorkBudgetPerPass"),                 TEXT("1000")                },
	{ TEXT("RouteWiresOnFormat = true"),                 TEXT("RouteWiresOnFormat"),                TEXT("true")                },
	{ TEXT("RouteDataWires = false"),                    TEXT("RouteDataWires"),                    TEXT("false")               },
	{ TEXT("LongDataWireColumns = 64"),                  TEXT("LongDataWireColumns"),               TEXT("64")                  },
	{ TEXT("ReplaceAuthoredReroutes = true"),            TEXT("ReplaceAuthoredReroutes"),           TEXT("true")                },
	{ TEXT("ObstacleClearance = 0"),                     TEXT("ObstacleClearance"),                 TEXT("0")                   },
	{ TEXT("RouteSearchStep = 1"),                       TEXT("RouteSearchStep"),                   TEXT("1")                   },
	{ TEXT("WireModel = straight"),                      TEXT("WireModel"),                         TEXT("Straight")            },
	{ TEXT("WireDrawing = Straight"),                    TEXT("WireDrawing"),                       TEXT("Straight")            },
	{ TEXT("ColumnReroutes = true"),                     TEXT("ColumnReroutes"),                    TEXT("true")                },
	{ TEXT("MaxReroutesPerWire = 1"),                    TEXT("MaxReroutesPerWire"),                TEXT("1")                   },
	{ TEXT("LaneRowSpacing = 40.5"),                     TEXT("LaneRowSpacing"),                    TEXT("40.5")                },
	{ TEXT("LaneMaxDistanceCells = 0"),                  TEXT("LaneMaxDistanceCells"),              TEXT("0")                   },
	{ TEXT("LaneReroutes = Branches"),                   TEXT("LaneReroutes"),                      TEXT("Branches")            },
	{ TEXT("LaneBranchReroute = NextEntry"),             TEXT("LaneBranchReroute"),                 TEXT("NextEntry")           },
	{ TEXT("LaneEndsAtPreviousColumn = false"),          TEXT("LaneEndsAtPreviousColumn"),          TEXT("false")               },
	{ TEXT("WiresFromOnePinShareLane = false"),          TEXT("WiresFromOnePinShareLane"),          TEXT("false")               },
	{ TEXT("SharedLaneSingleSide = false"),              TEXT("SharedLaneSingleSide"),              TEXT("false")               },
	{ TEXT("LaneClearsOnlyNearReroutes = true"),         TEXT("LaneClearsOnlyNearReroutes"),        TEXT("true")                },
	{ TEXT("LaneClimbsToUpperReaders = true"),           TEXT("LaneClimbsToUpperReaders"),          TEXT("true")                },
	{ TEXT("LaneBundlesFromOneNode = TogetherBelow"),    TEXT("LaneBundlesFromOneNode"),            TEXT("TogetherBelow")       },
	{ TEXT("ReserveRowsForDataWires = RowsOnly"),        TEXT("ReserveRowsForDataWires"),           TEXT("RowsOnly")            },
	{ TEXT("NearMissWireTakesLane = false"),             TEXT("NearMissWireTakesLane"),             TEXT("false")               },
	{ TEXT("LaneEndsWithCornerReroute = false"),         TEXT("LaneEndsWithCornerReroute"),         TEXT("false")               },
	{ TEXT("CornerClimbInColumnGap = false"),            TEXT("CornerClimbInColumnGap"),            TEXT("false")               },
	{ TEXT("EntryOrder = Begin*\nEntryOrder = *"),       TEXT("EntryOrder"),                        TEXT("Begin*  *")           },
	{ TEXT("GenericAlgorithm = LayerSweep"),             TEXT("GenericAlgorithm"),                  TEXT("LayerSweep")          },
	{ TEXT("GenericLayerGap = 0"),                       TEXT("GenericLayerGap"),                   TEXT("0")                   },
	{ TEXT("GenericNodeGap = 1024"),                     TEXT("GenericNodeGap"),                    TEXT("1024")                },
	{ TEXT("GenericCommentPadding = 1"),                 TEXT("GenericCommentPadding"),             TEXT("1")                   },
	{ TEXT("GenericCrossingReductionSweeps = 100"),      TEXT("GenericCrossingReductionSweeps"),    TEXT("100")                 },
	{ TEXT("GenericGroupBlueprintInputs = false"),       TEXT("GenericGroupBlueprintInputs"),       TEXT("false")               },
	{ TEXT("GenericInputGroupSpacingScale = 10"),        TEXT("GenericInputGroupSpacingScale"),     TEXT("10.0")                },
	{ TEXT("DisableFormat = true"),                      TEXT("DisableFormat"),                     TEXT("true")                },
};

constexpr FExpectedRule OtherLetterCase[] = {
	{ TEXT("cellsize = 64"),                 TEXT("CellSize"),          TEXT("64")        },
	{ TEXT("WIREMODEL = straight"),          TEXT("WireModel"),         TEXT("Straight")  },
	{ TEXT("branchpathpacking = wholepath"), TEXT("BranchPathPacking"), TEXT("WholePath") },
};

constexpr const TCHAR* PreReleaseLines[] = {
	TEXT("MinimumProviderGapCells = 2"),
	TEXT("RequireFixedPoint = false"),
	TEXT("BranchSliceGapCells = 3"),
	TEXT("MaxRerouteKnotsPerWire = 4"),
	TEXT("LaneBranchKnot = NextEntry"),
	TEXT("LanePitch = Cell"),
	TEXT("LaneStyle = Layout"),
	TEXT("LaneRulePreset = Layout"),
	TEXT("CleanUpReroutes = true"),
	TEXT("SubsectionGapCells = 2"),
	TEXT("SubsectionMinGapCells = 1"),
	TEXT("SubsectionOrder = Lifecycle"),
	TEXT("AlignSubsectionBounds = true"),
	TEXT("SubsectionDataFlow = ShiftRight"),
	TEXT("AllowSequenceInsertion = false"),
	TEXT("MinimumColumnGapCells = 1"),
};

constexpr const TCHAR* InvalidLines[] = {
	TEXT("InheritParentConfig = maybe"),
	TEXT("LayoutMode = Something"),
	TEXT("PreserveLayoutMethod = x"),
	TEXT("CellSize = 0"),
	TEXT("ColumnGap = 1025"),
	TEXT("DataNodeGapCells = 65"),
	TEXT("GridSnap = yes"),
	TEXT("InputLayout = Below"),
	TEXT("InputLayout = StackBelowConsumer"),
	TEXT("BranchPathPacking = 7"),
	TEXT("ReserveRowsForDataWires = 1"),
	TEXT("LaneRowSpacing = 0"),
	TEXT("EntryOrder ="),
	TEXT("GenericInputGroupSpacingScale = 0"),
	TEXT("GenericAlgorithm = Nope"),
	TEXT("CrossingReductionSweeps = 33"),
	TEXT("WorkBudgetPerPass = 999"),
	TEXT("UnknownRuleName = 1"),
	TEXT("JoinedNodesOnMainLineSide = 1"),
	TEXT("LaneMaxDistanceCells = -1"),
	TEXT("ColumnGap = 256.5"),
	TEXT("ColumnGap = 99999999999999999999"),
	TEXT("ColumnGap = 2e2"),
};

struct FReportedLine
{
	const TCHAR* Contents;
	const TCHAR* Key;
	int32 LineNumber;
};

constexpr FReportedLine RejectedNumbers[] = {
	{ TEXT("Version = 1\nCellSize = 1.5\n"),                               TEXT("CellSize"),                      2 },
	{ TEXT("Version = 1\nCellSize = 1e3\n"),                               TEXT("CellSize"),                      2 },
	{ TEXT("Version = 1\nCellSize = \u00B2\n"),                            TEXT("CellSize"),                      2 },
	{ TEXT("Version = 1\nColumnGap = 2147483648\n"),                       TEXT("ColumnGap"),                     2 },
	{ TEXT("Version = 1\nWorkBudgetPerPass = 99999999999999999999\n"),     TEXT("WorkBudgetPerPass"),             2 },
	{ TEXT("Version = 1\nWorkBudgetPerPass = \u0661\u0662\u0663\u0664\n"), TEXT("WorkBudgetPerPass"),             2 },
	{ TEXT("Version = 1\nWorkBudgetPerPass = \uFF11\uFF10\uFF10\uFF10\n"), TEXT("WorkBudgetPerPass"),             2 },
	{ TEXT("Version = 1\nWorkBudgetPerPass = \u0966\n"),                   TEXT("WorkBudgetPerPass"),             2 },
	{ TEXT("Version = 1\nBranchPathPacking = +1\n"),                       TEXT("BranchPathPacking"),             2 },
	{ TEXT("Version = 1\nBranchPathPacking = \uFF11\n"),                   TEXT("BranchPathPacking"),             2 },
	{ TEXT("Version = 1\nReserveRowsForDataWires = 1.0\n"),                TEXT("ReserveRowsForDataWires"),       2 },
	{ TEXT("Version = 1\nLaneBundlesFromOneNode = 1e0\n"),                 TEXT("LaneBundlesFromOneNode"),        2 },
	{ TEXT("Version = 1\nLaneRowSpacing = 16\u0661\n"),                    TEXT("LaneRowSpacing"),                2 },
	{ TEXT("Version = 1\nLaneRowSpacing = 1e3\n"),                         TEXT("LaneRowSpacing"),                2 },
	{ TEXT("Version = 1\nGenericInputGroupSpacingScale = 0.5\u0661\n"),    TEXT("GenericInputGroupSpacingScale"), 2 },
	{ TEXT("Version = 1.5\n"),											 TEXT("Version"),                       1 },
	{ TEXT("Version = 1e0\n"),											 TEXT("Version"),                       1 },
	{ TEXT("Version = 4294967297\n"),									  TEXT("Version"),                       1 },
	{ TEXT("Version = \uFF11\n"),										  TEXT("Version"),                       1 },
	{ TEXT("Version = \u0661\n"),										  TEXT("Version"),                       1 },
};

constexpr FReportedLine DuplicateKeys[] = {
	{ TEXT("Version = 1\nCellSize = 64\nCellSize = 96\n"),                             TEXT("CellSize"),            3 },
	{ TEXT("Version = 1\ncellsize = 64\nCellSize = 64\n"),                             TEXT("CellSize"),            3 },
	{ TEXT("Version = 1\nLaneRowSpacing = Cell\nLaneRowSpacing = 32\n"),               TEXT("LaneRowSpacing"),      3 },
	{ TEXT("Version = 1\nVersion = 1\n"),											  TEXT("Version"),             2 },
	{ TEXT("Version = 1\ninheritparentconfig = false\nInheritParentConfig = false\n"), TEXT("InheritParentConfig"), 3 },
};

constexpr FReportedLine InvalidEntryOrderPatterns[] = {
	{ TEXT("Version = 1\nEntryOrder = ^Event:(Unclosed\nEntryOrder = *\n"), TEXT("EntryOrder"), 2 },
	{ TEXT("Version = 1\nEntryOrder = *\nEntryOrder = [z-a]\n"),            TEXT("EntryOrder"), 3 },
};

[[nodiscard]]
FString JoinLines(const TConstArrayView<FExpectedRule> Rules)
{
	TArray<FString> Lines{ FString(TEXT("Version = 1")) };
	for (const FExpectedRule& Rule : Rules)
	{
		Lines.Add(Rule.Line);
	}
	return FString::Join(Lines, TEXT("\n")) + TEXT("\n");
}

[[nodiscard]]
FString KeyOfLine(const TCHAR* Line)
{
	FString Key;
	FString Value;
	if (!FString(Line).Split(TEXT("="), &Key, &Value)) { return FString(Line); }
	return Key.TrimStartAndEnd();
}

BEGIN_DEFINE_SPEC(
	FGraphFormattingStyleRulesSpec,
	"Project.Unit Tests.GraphFormatter.Style.Rules",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
FString Root;

FGraphFormattingStyle LoadText(const FString& Contents)
{
	TestTrue(
		TEXT("wrote the style file"), FFileHelper::SaveStringToFile(Contents, *FPaths::Combine(Root, TEXT(".graph-format")))
	);
	return FGraphFormattingStyle::LoadForDirectory(Root, Root);
}

void ExpectDescribed(const FGraphFormattingStyle& Style, const TConstArrayView<FExpectedRule> Rules)
{
	for (const FExpectedRule& Rule : Rules)
	{
		TestEqual(*FString::Printf(TEXT("%s reads back"), Rule.Line), Style.DescribeRule(Rule.Rule), FString(Rule.Described));
		TestTrue(*FString::Printf(TEXT("%s names its line"), Rule.Line), Style.RuleSources.Contains(Rule.Rule));
	}
}

[[nodiscard]]
bool IsReported(const FGraphFormattingStyle& Style, const FString& Key) const
{
	return Style.Diagnostics.ContainsByPredicate([&Key](const FString& Diagnostic) { return Diagnostic.Contains(Key); });
}

[[nodiscard]]
int32 CountReportsAt(const FGraphFormattingStyle& Style, const FReportedLine& Line) const
{
	const FString Location = FString::Printf(TEXT(".graph-format:%d "), Line.LineNumber);
	const FString QuotedKey = FString::Printf(TEXT("'%s'"), Line.Key);
	return static_cast<int32>(Algo::CountIf(
		Style.Diagnostics,
		[&Location, &QuotedKey](const FString& Diagnostic)
		{
			const bool bAtLine = Diagnostic.Contains(Location);
			return bAtLine && Diagnostic.Contains(QuotedKey, ESearchCase::CaseSensitive);
		}
	));
}

void ExpectReportedOnce(const FReportedLine& Line)
{
	const FGraphFormattingStyle Style = LoadText(Line.Contents);
	const FString Name = FString(Line.Contents).Replace(TEXT("\n"), TEXT(" | "));
	TestFalse(*FString::Printf(TEXT("[%s] is invalid"), *Name), Style.bIsValid);
	TestEqual(
		*FString::Printf(TEXT("[%s] reports line %d once, naming '%s'"), *Name, Line.LineNumber, Line.Key),
		CountReportsAt(Style, Line),
		1
	);
}

[[nodiscard]]
FString HelpLineOf(const TCHAR* Rule) const
{
	TArray<FString> Lines;
	FGraphFormattingStyle().DescribeRules().ParseIntoArrayLines(Lines);
	const FString Prefix = FString::Printf(TEXT("  %s = "), Rule);
	const FString* Line =
		Lines.FindByPredicate([&Prefix](const FString& Candidate) { return Candidate.StartsWith(Prefix); });
	return Line != nullptr ? *Line : FString();
}
END_DEFINE_SPEC(FGraphFormattingStyleRulesSpec)

void FGraphFormattingStyleRulesSpec::Define()
{
	BeforeEach(
		[this]()
		{
			Root = FPaths::ConvertRelativePathToFull(
				FPaths::Combine(
					FPaths::AutomationTransientDir(), TEXT("GraphFormatterRules"), FGuid::NewGuid().ToString(EGuidFormats::Digits)
				)
			);
			IFileManager::Get().MakeDirectory(*Root, true);
		}
	);
	AfterEach([this]() { IFileManager::Get().DeleteDirectory(*Root, false, true); });

	Describe(
		TEXT("Every rule reads back"),
		[this]()
		{
			It(TEXT("Given the rule table when compared with the documented rules then every documented rule is covered"),
			   [this]()
			   {
				   for (const FString& Name : FGraphFormattingStyle::GetRuleNames())
				   {
					   const bool bCovered = Algo::AnyOf(
						   EveryRuleAwayFromDefault, [&Name](const FExpectedRule& Rule) { return Name == Rule.Rule; }
					   );
					   TestTrue(*FString::Printf(TEXT("%s has a read-back case"), *Name), bCovered);
				   }
			   });

			It(TEXT("Given every rule set away from its default when loaded then each rule describes the value written"),
			   [this]()
			   {
				   const FGraphFormattingStyle Style = LoadText(JoinLines(EveryRuleAwayFromDefault));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("no notes"), Style.Diagnostics.Num(), 0);
				   ExpectDescribed(Style, EveryRuleAwayFromDefault);
			   });

			It(TEXT("Given each built-in default written back when loaded then every rule keeps its default"),
			   [this]()
			   {
				   const FGraphFormattingStyle BuiltIn;
				   TArray<FString> Lines{ FString(TEXT("Version = 1")) };
				   for (const FString& Name : FGraphFormattingStyle::GetRuleNames())
				   {
					   if (Name != TEXT("EntryOrder"))
					   {
						   Lines.Add(FString::Printf(TEXT("%s = %s"), *Name, *BuiltIn.DescribeRule(Name)));
					   }
				   }
				   const FGraphFormattingStyle Style = LoadText(FString::Join(Lines, TEXT("\n")));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("no notes"), Style.Diagnostics.Num(), 0);
				   for (const FString& Name : FGraphFormattingStyle::GetRuleNames())
				   {
					   TestEqual(
						   *FString::Printf(TEXT("%s keeps its default"), *Name),
						   Style.DescribeRule(Name),
						   BuiltIn.DescribeRule(Name)
					   );
				   }
			   });
		}
	);

	Describe(
		TEXT("Rule names"),
		[this]()
		{
			It(TEXT("Given rule names and values in another letter case when loaded then each sets its rule"),
			   [this]()
			   {
				   const FGraphFormattingStyle Style = LoadText(JoinLines(OtherLetterCase));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("no notes"), Style.Diagnostics.Num(), 0);
				   ExpectDescribed(Style, OtherLetterCase);
			   });

			It(TEXT("Given rule names used before the first release when loaded then each is an unknown rule"),
			   [this]()
			   {
				   TArray<FString> Lines{ FString(TEXT("Version = 1")) };
				   for (const TCHAR* Line : PreReleaseLines)
				   {
					   Lines.Add(Line);
				   }
				   const FGraphFormattingStyle Style = LoadText(FString::Join(Lines, TEXT("\n")));
				   TestFalse(TEXT("invalid"), Style.bIsValid);
				   TestEqual(
					   TEXT("one report per line"),
					   Style.Diagnostics.Num(),
					   static_cast<int32>(UE_ARRAY_COUNT(PreReleaseLines))
				   );
				   for (const TCHAR* Line : PreReleaseLines)
				   {
					   const FString Key = KeyOfLine(Line);
					   TestTrue(
						   *FString::Printf(TEXT("%s is an unknown rule"), *Key),
						   IsReported(Style, FString::Printf(TEXT("unknown rule '%s'"), *Key))
					   );
				   }
			   });
		}
	);

	Describe(
		TEXT("Invalid lines"),
		[this]()
		{
			It(TEXT("Given invalid values and an unknown rule when loaded then each line is reported and the style is invalid"),
			   [this]()
			   {
				   for (const TCHAR* Line : InvalidLines)
				   {
					   const FGraphFormattingStyle Style = LoadText(
						   FString::Printf(TEXT("Version = 1\n%s\nLaneBundlesFromOneNode = TogetherBelow\n"), Line)
					   );
					   TestFalse(*FString::Printf(TEXT("%s makes the style invalid"), Line), Style.bIsValid);
					   TestEqual(*FString::Printf(TEXT("%s gives one report"), Line), Style.Diagnostics.Num(), 1);
					   TestTrue(*FString::Printf(TEXT("%s is reported"), Line), IsReported(Style, KeyOfLine(Line)));
					   TestEqual(
						   *FString::Printf(TEXT("a valid line after %s still applies"), Line),
						   Style.DescribeRule(TEXT("LaneBundlesFromOneNode")),
						   FString(TEXT("TogetherBelow"))
					   );
				   }
			   });

			It(TEXT("Given a version that is not a number when loaded then the value and the missing version are both reported"),
			   [this]()
			   {
				   const FGraphFormattingStyle Style = LoadText(TEXT("Version = x\n"));
				   TestFalse(TEXT("invalid"), Style.bIsValid);
				   TestEqual(TEXT("two reports"), Style.Diagnostics.Num(), 2);
			   });
		}
	);

	Describe(
		TEXT("Whole numbers"),
		[this]()
		{
			It(TEXT("Given a count, version, named or decimal value that is not plain ASCII in range when loaded then its line is reported"),
			   [this]()
			   {
				   for (const FReportedLine& Line : RejectedNumbers)
				   {
					   ExpectReportedOnce(Line);
				   }
			   });
		}
	);

	Describe(
		TEXT("Duplicate keys"),
		[this]()
		{
			It(TEXT("Given a rule set twice in one file when loaded then the second line is reported and the style is invalid"),
			   [this]()
			   {
				   for (const FReportedLine& Line : DuplicateKeys)
				   {
					   ExpectReportedOnce(Line);
				   }
			   });

			It(TEXT("Given EntryOrder on several lines when loaded then each line adds a band and nothing is reported"),
			   [this]()
			   {
				   const FGraphFormattingStyle Style =
					   LoadText(TEXT("Version = 1\nEntryOrder = ^Event:A$\nEntryOrder = *\n"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("no notes"), Style.Diagnostics.Num(), 0);
				   TestEqual(TEXT("two bands"), Style.EntryOrder.Num(), 2);
			   });
		}
	);

	Describe(
		TEXT("Entry order patterns"),
		[this]()
		{
			It(TEXT("Given an EntryOrder pattern that is not a valid regular expression when loaded then its line is reported"),
			   [this]()
			   {
				   for (const FReportedLine& Line : InvalidEntryOrderPatterns)
				   {
					   ExpectReportedOnce(Line);
				   }
			   });
		}
	);

	Describe(
		TEXT("Lane limits"),
		[this]()
		{
			It(TEXT("Given LaneMaxDistanceCells at and past the 256-cell lane search limit when loaded then 256 loads and 257 is reported"),
			   [this]()
			   {
				   const FGraphFormattingStyle AtLimit = LoadText(TEXT("Version = 1\nLaneMaxDistanceCells = 256\n"));
				   TestTrue(TEXT("256 is valid"), AtLimit.bIsValid);
				   TestEqual(TEXT("256 reads back"), AtLimit.LaneMaxDistanceCells, 256);
				   ExpectReportedOnce({ TEXT("Version = 1\nLaneMaxDistanceCells = 257\n"), TEXT("LaneMaxDistanceCells"), 2 });
			   });

			It(TEXT("Given LaneRowSpacing at and past 1024 graph units when loaded then 1024 loads and 1025 is reported"),
			   [this]()
			   {
				   const FGraphFormattingStyle AtLimit = LoadText(TEXT("Version = 1\nLaneRowSpacing = 1024\n"));
				   TestTrue(TEXT("1024 is valid"), AtLimit.bIsValid);
				   TestEqual(TEXT("1024 reads back"), AtLimit.LaneRowSpacing, 1024.0);
				   ExpectReportedOnce({ TEXT("Version = 1\nLaneRowSpacing = 1025\n"), TEXT("LaneRowSpacing"), 2 });
			   });

			It(TEXT("Given the LaneMaxDistanceCells help when listed then it names the built-in limit in cells"),
			   [this]()
			   {
				   const FString Help = HelpLineOf(TEXT("LaneMaxDistanceCells"));
				   TestTrue(*FString::Printf(TEXT("help names 256 cells: %s"), *Help), Help.Contains(TEXT("256 cells")));
			   });
		}
	);

	Describe(
		TEXT("InputLayout"),
		[this]()
		{
			It(TEXT("Given each InputLayout value when loaded then it reads back and an unknown value is reported once"),
			   [this]()
			   {
				   TestFalse(TEXT("inputs go above and below by default"), FGraphFormattingStyle().bStackInputsBelowReader);
				   const FGraphFormattingStyle Stacked = LoadText(TEXT("Version = 1\nInputLayout = StackBelowReader\n"));
				   TestTrue(TEXT("stacked is valid"), Stacked.bIsValid);
				   TestTrue(TEXT("stacked"), Stacked.bStackInputsBelowReader);
				   TestEqual(
					   TEXT("stacked reads back"), Stacked.DescribeRule(TEXT("InputLayout")), FString(TEXT("StackBelowReader"))
				   );
				   TestTrue(
					   TEXT("stacked names its line"),
					   Stacked.RuleSources.FindRef(TEXT("InputLayout")).EndsWith(TEXT(".graph-format:2"))
				   );
				   const FGraphFormattingStyle Split = LoadText(TEXT("Version = 1\ninputlayout = aboveandbelow\n"));
				   TestTrue(TEXT("above and below is valid"), Split.bIsValid);
				   TestFalse(TEXT("above and below"), Split.bStackInputsBelowReader);
				   TestEqual(
					   TEXT("above and below reads back"),
					   Split.DescribeRule(TEXT("InputLayout")),
					   FString(TEXT("AboveAndBelow"))
				   );
				   const FGraphFormattingStyle Unknown = LoadText(TEXT("Version = 1\nInputLayout = Sideways\n"));
				   TestFalse(TEXT("an unknown value is invalid"), Unknown.bIsValid);
				   TestEqual(TEXT("one report"), Unknown.Diagnostics.Num(), 1);
				   const FString Reported = Unknown.Diagnostics.IsEmpty() ? FString() : Unknown.Diagnostics[0];
				   TestTrue(
					   *FString::Printf(TEXT("the report keeps its wording: %s"), *Reported),
					   Reported.EndsWith(TEXT(".graph-format:2 has invalid value 'Sideways' for 'InputLayout'."))
				   );
			   });
		}
	);

	Describe(
		TEXT("WireDrawing"),
		[this]()
		{
			It(TEXT("Given WireDrawing = Editor or Straight when loaded then the style draws wires that way"),
			   [this]()
			   {
				   TestTrue(
					   TEXT("the editor draws wires by default"),
					   FGraphFormattingStyle().WireDrawing == EGraphWireDrawing::Editor
				   );
				   const FGraphFormattingStyle Editor = LoadText(TEXT("Version = 1\nWireDrawing = Editor\n"));
				   TestTrue(TEXT("Editor is valid"), Editor.bIsValid);
				   TestTrue(TEXT("Editor"), Editor.WireDrawing == EGraphWireDrawing::Editor);
				   TestEqual(TEXT("Editor reads back"), Editor.DescribeRule(TEXT("WireDrawing")), FString(TEXT("Editor")));
				   const FGraphFormattingStyle Straight = LoadText(TEXT("Version = 1\nwiredrawing = straight\n"));
				   TestTrue(TEXT("Straight is valid"), Straight.bIsValid);
				   TestTrue(TEXT("Straight"), Straight.WireDrawing == EGraphWireDrawing::Straight);
				   TestEqual(
					   TEXT("Straight reads back"), Straight.DescribeRule(TEXT("WireDrawing")), FString(TEXT("Straight"))
				   );
			   });

			It(TEXT("Given an unknown WireDrawing value when loaded then the value is reported as invalid"),
			   [this]()
			   {
				   const FGraphFormattingStyle Style = LoadText(TEXT("Version = 1\nWireDrawing = Curved\n"));
				   TestFalse(TEXT("invalid"), Style.bIsValid);
				   TestTrue(TEXT("the value is named"), IsReported(Style, TEXT("invalid value 'Curved' for 'WireDrawing'")));
			   });
		}
	);
}
} // namespace GraphFormatter::StyleRuleTests

#endif
