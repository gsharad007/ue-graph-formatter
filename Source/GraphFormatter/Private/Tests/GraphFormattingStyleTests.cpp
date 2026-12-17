/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormattingStyle.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"

namespace GraphFormatter::Tests
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormattingProjectStyleTest,
	"Project.Unit Tests.GraphFormatter.Style.ProjectCanonicalContract",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormattingProjectStyleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphFormattingStyle Style = FGraphFormattingStyle::Load();
	TestTrue(TEXT("checked-in project style parses"), Style.bIsValid);
	TestEqual(TEXT("project style selects canonical reflow"), Style.LayoutMode, EGraphFormatterK2LayoutMode::FullReflow);
	TestEqual(TEXT("execution columns are 160 units apart"), Style.ColumnGap, 160);
	TestEqual(TEXT("project style requires one-cell data node gaps"), Style.DataNodeGapCells, 1);
	TestEqual(TEXT("subsections start on four-cell lines"), Style.EventGroupGridCells, 4);
	TestEqual(TEXT("at least two cells below the previous subsection"), Style.EventGroupMinGapCells, 2);
	TestFalse(TEXT("bound events start in the origin column"), Style.bBoundEventsBeforeBinder);
	TestTrue(TEXT("bound events come right after their binder's group"), Style.bBoundEventsFollowBinder);
	TestTrue(TEXT("ordinary Format Graph routes wires"), Style.bRouteWiresOnFormat);
	TestTrue(TEXT("subsections shift right of data they read"), Style.bEventGroupDataFlowShiftsRight);
	TestTrue(TEXT("project style requires an in-memory fixed point"), Style.bRequireStableResult);
	TestTrue(TEXT("subsections follow lifecycle order"), Style.bLifecycleEventGroupOrder);
	TestTrue(TEXT("the event node starts on the major grid"), Style.AlignEventGroupBounds == EGraphEventGroupAlignment::EventNode);
	TestTrue(TEXT("a whole-graph format starts at the origin"), Style.bStartAtGraphOrigin);
	TestTrue(TEXT("inputs stack from the consumer top"), Style.bStackInputsBelowReader);
	TestEqual(TEXT("branch slices are two cells apart"), Style.BranchPathGapCells, 2);
	TestTrue(TEXT("routed wires get column reroutes"), Style.bColumnReroutes);
	TestTrue(TEXT("the knot cap fits column reroutes"), Style.MaxReroutesPerWire >= 16);
	TestTrue(TEXT("a routed format cleans up author reroutes"), Style.bReplaceAuthoredReroutes);
	TestTrue(TEXT("lifecycle bands are explicit"), !Style.EntryOrder.IsEmpty());
	TestFalse(TEXT("the project root is formatted"), Style.bDisableFormat);
	TestEqual(TEXT("one cell is 128 units"), Style.CellSize, 128);
	TestEqual(TEXT("comment padding"), Style.CommentPadding, 64);
	TestEqual(TEXT("obstacle clearance"), Style.ObstacleClearance, 48);
	TestEqual(TEXT("route search step"), Style.RouteSearchStep, 32);
	TestTrue(TEXT("Preserve Human Layout rebuilds each group"), Style.bPreserveRebuildsEachGroup);
	TestTrue(TEXT("lanes clear only nodes near their reroutes"), Style.bLaneClearsOnlyNearReroutes);
	TestTrue(TEXT("lanes climb to upper readers"), Style.bLaneClimbsToUpperReaders);
	TestTrue(TEXT("lanes from one node are planned together"), Style.LaneBundlesFromOneNode == EGraphLaneBundles::Together);
	TestTrue(TEXT("no rows are reserved for data wires"), Style.ReserveRowsForDataWires == EGraphReservedRows::Off);
	TestTrue(TEXT("branch paths pack by column"), Style.BranchPathPacking == EGraphBranchPathPacking::Columns);
	const FString ProjectFileLine = Style.SourcePath + TEXT(":");
	for (const FString& Name : FGraphFormattingStyle::GetRuleNames())
	{
		const FString* Source = Style.RuleSources.Find(Name);
		const bool bSetByProjectFile = Source != nullptr && Source->StartsWith(ProjectFileLine);
		TestTrue(*FString::Printf(TEXT("the project file sets %s"), *Name), bSetByProjectFile);
	}
	TestEqual(TEXT("the project file has no notes"), Style.Diagnostics.Num(), 0);

	UFormatterSettings* Applied = NewObject<UFormatterSettings>(GetTransientPackage());
	Style.ApplyTo(*Applied);
	TestEqual(TEXT("the applied cell size is the file's"), Applied->K2LayoutCellSize, Style.CellSize);
	TestEqual(TEXT("the applied column gap is the file's"), Applied->K2HorizontalSpacing, Style.ColumnGap);
	TestEqual(TEXT("the applied reroute cap is the file's"), Applied->K2MaxGeneratedKnots, Style.MaxReroutesPerWire);
	TestEqual(TEXT("the applied generic layer gap is the file's"), Applied->HorizontalSpacing, Style.GenericLayerGap);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormattingProjectWireDrawingTest,
	"Project.Unit Tests.GraphFormatter.Style.ProjectWireDrawing",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormattingProjectWireDrawingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphFormattingStyle Style = FGraphFormattingStyle::Load();
	TestTrue(TEXT("checked-in project style parses"), Style.bIsValid);
	const FString* Source = Style.RuleSources.Find(TEXT("WireDrawing"));
	const bool bSetByProjectFile = Source != nullptr && Source->StartsWith(Style.SourcePath + TEXT(":"));
	TestTrue(TEXT("the project file sets WireDrawing"), bSetByProjectFile);
	TestTrue(TEXT("the editor draws the project's wires"), Style.WireDrawing == EGraphWireDrawing::Editor);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FShowSettingsTargetArgumentTest,
	"Project.Unit Tests.GraphFormatter.Style.ShowSettingsTargetArgument",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FShowSettingsTargetArgumentTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FString Project = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	const TOptional<FString> GraphFolder = FPaths::Combine(Project, TEXT("Content/Doors"));
	const TArray<FString> ContentFolder{ FString(TEXT("/Game/Blueprints")) };
	const TValueOrError<FStyleSettingsTarget, FString> Folder =
		ChooseStyleSettingsTarget(ContentFolder, GraphFolder, Project);
	if (!TestTrue(TEXT("a content path resolves"), Folder.HasValue())) { return false; }
	TestTrue(TEXT("an argument beats the active graph"), Folder.GetValue().Scope == EStyleSettingsScope::Folder);
	const FString Content = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir());
	const FString& Directory = Folder.GetValue().Directory;
	const bool bInContent = FPaths::IsSamePath(Directory, Content) || FPaths::IsUnderDirectory(Directory, Content);
	TestTrue(*FString::Printf(TEXT("/Game/Blueprints resolves inside the content folder: %s"), *Directory), bInContent);
	const TArray<FString> NotAPath{ FString(TEXT("NotAContentPath")) };
	const TValueOrError<FStyleSettingsTarget, FString> Refused = ChooseStyleSettingsTarget(NotAPath, GraphFolder, Project);
	const bool bNamesArgument = Refused.HasError() && Refused.GetError().Contains(TEXT("NotAContentPath"));
	TestTrue(TEXT("a non-content path is refused and named"), bNamesArgument);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FShowSettingsTargetWithoutArgumentTest,
	"Project.Unit Tests.GraphFormatter.Style.ShowSettingsTargetWithoutArgument",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FShowSettingsTargetWithoutArgumentTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FString Project = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	const FString GraphFolder = FPaths::Combine(Project, TEXT("Content/Doors"));
	const TValueOrError<FStyleSettingsTarget, FString> Active = ChooseStyleSettingsTarget({}, GraphFolder, Project);
	if (!TestTrue(TEXT("the active graph resolves"), Active.HasValue())) { return false; }
	TestTrue(TEXT("no argument uses the active graph"), Active.GetValue().Scope == EStyleSettingsScope::ActiveGraph);
	TestEqual(TEXT("the active graph's folder"), Active.GetValue().Directory, GraphFolder);
	const FString ActiveLabel = DescribeStyleSettingsTarget(Active.GetValue());
	TestTrue(*FString::Printf(TEXT("the label names the folder: '%s'"), *ActiveLabel), ActiveLabel.Contains(GraphFolder));

	const TValueOrError<FStyleSettingsTarget, FString> NoGraph = ChooseStyleSettingsTarget({}, {}, Project);
	if (!TestTrue(TEXT("no graph resolves"), NoGraph.HasValue())) { return false; }
	TestTrue(TEXT("no graph uses the project"), NoGraph.GetValue().Scope == EStyleSettingsScope::ProjectDefaults);
	TestEqual(TEXT("the project folder"), NoGraph.GetValue().Directory, Project);
	const FString NoGraphLabel = DescribeStyleSettingsTarget(NoGraph.GetValue());
	TestTrue(
		*FString::Printf(TEXT("the label says project defaults: '%s'"), *NoGraphLabel),
		NoGraphLabel.Contains(TEXT("project defaults"))
	);
	return true;
}
} // namespace GraphFormatter::Tests

#endif
