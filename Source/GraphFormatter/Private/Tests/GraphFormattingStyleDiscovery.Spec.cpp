/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormattingStyle.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/Package.h"

namespace GraphFormatter::StyleDiscoveryTests
{
BEGIN_DEFINE_SPEC(
	FGraphFormattingStyleDiscoverySpec,
	"Project.Unit Tests.GraphFormatter.Style.Discovery",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
FString Root;

FString Folder(const TCHAR* Relative) const { return FPaths::Combine(Root, Relative); }

void Write(const TCHAR* RelativeFolder, const FString& Contents)
{
	const FString Directory = Folder(RelativeFolder);
	IFileManager::Get().MakeDirectory(*Directory, true);
	TestTrue(
		*FString::Printf(TEXT("wrote %s/.graph-format"), RelativeFolder),
		FFileHelper::SaveStringToFile(Contents, *FPaths::Combine(Directory, TEXT(".graph-format")))
	);
}

FGraphFormattingStyle LoadAt(const TCHAR* RelativeFolder) const
{
	const FString Directory = Folder(RelativeFolder);
	IFileManager::Get().MakeDirectory(*Directory, true);
	return FGraphFormattingStyle::LoadForDirectory(Directory, Root);
}
END_DEFINE_SPEC(FGraphFormattingStyleDiscoverySpec)

void FGraphFormattingStyleDiscoverySpec::Define()
{
	BeforeEach(
		[this]()
		{
			Root = FPaths::ConvertRelativePathToFull(
				FPaths::Combine(
					FPaths::AutomationTransientDir(), TEXT("GraphFormatterStyle"), FGuid::NewGuid().ToString(EGuidFormats::Digits)
				)
			);
			IFileManager::Get().MakeDirectory(*Root, true);
		}
	);
	AfterEach([this]() { IFileManager::Get().DeleteDirectory(*Root, false, true); });

	Describe(
		TEXT("Folder lookup works like clang-format"),
		[this]()
		{
			It(TEXT("Given no file up to the stop folder when loaded then built-in defaults apply"),
			   [this]()
			   {
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("no files applied"), Style.AppliedFiles.Num(), 0);
				   TestFalse(TEXT("formatting enabled"), Style.bDisableFormat);
			   });

			It(TEXT("Given only a root file when loading a nested folder then the root file applies"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEventGroupGridCells = 6\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("root gap"), Style.EventGroupGridCells, 6);
				   TestEqual(TEXT("one file applied"), Style.AppliedFiles.Num(), 1);
			   });

			It(TEXT("Given a nearer file without InheritParentConfig when loaded then it replaces its parents"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEventGroupGridCells = 6\n"));
				   Write(TEXT("A"), TEXT("Version = 1\nBranchPathGapCells = 2\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("parent gap not inherited"), Style.EventGroupGridCells, 4);
				   TestEqual(TEXT("child rule applies"), Style.BranchPathGapCells, 2);
				   TestEqual(TEXT("only the nearest file applied"), Style.AppliedFiles.Num(), 1);
			   });

			It(TEXT("Given InheritParentConfig on every level when loaded then files apply farthest first"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEventGroupGridCells = 6\nBranchPathGapCells = 1\n"));
				   Write(TEXT("A"), TEXT("InheritParentConfig = true\nBranchPathGapCells = 3\n"));
				   Write(TEXT("A/B"), TEXT("InheritParentConfig = true\nColumnGap = 256\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B/C"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("root rule"), Style.EventGroupGridCells, 6);
				   TestEqual(TEXT("middle overrides root"), Style.BranchPathGapCells, 3);
				   TestEqual(TEXT("nearest rule"), Style.ColumnGap, 256);
				   TestEqual(TEXT("three files applied"), Style.AppliedFiles.Num(), 3);
				   TestTrue(TEXT("nearest is the source"), Style.SourcePath.Contains(TEXT("A/B")));
			   });

			It(TEXT("Given an inheriting file whose chain has no Version when loaded then the style is rejected"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("InheritParentConfig = true\nEventGroupGridCells = 6\n"));
				   TestFalse(TEXT("invalid"), LoadAt(TEXT("A")).bIsValid);
			   });

			It(TEXT("Given a child file with Version = -1 when loaded then it is reported as an unsupported version"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   Write(TEXT("A"), TEXT("InheritParentConfig = true\nVersion = -1\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A"));
				   TestFalse(TEXT("invalid"), Style.bIsValid);
				   TestTrue(
					   TEXT("the version is named"),
					   Style.Diagnostics.ContainsByPredicate([](const FString& Diagnostic)
															 { return Diagnostic.Contains(TEXT("style version -1")); })
				   );
			   });

			It(TEXT("Given an invalid nearer file when loaded then the style is rejected and names that file"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   Write(TEXT("A"), TEXT("InheritParentConfig = true\nNoSuchRule = 1\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A"));
				   TestFalse(TEXT("invalid"), Style.bIsValid);
				   TestTrue(
					   TEXT("diagnostic names the file"),
					   Style.Diagnostics.ContainsByPredicate([](const FString& Diagnostic)
															 { return Diagnostic.Contains(TEXT("NoSuchRule")); })
				   );
			   });

			It(TEXT("Given an unreadable nearer file over a valid parent when loaded then the style is rejected and names that file"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEventGroupGridCells = 6\n"));
				   Write(TEXT("A"), TEXT("Version = 1\n"));
				   const FString Locked = FPaths::Combine(Folder(TEXT("A")), TEXT(".graph-format"));
				   const TUniquePtr<IFileHandle> ExclusiveLock(
					   FPlatformFileManager::Get().GetPlatformFile().OpenWrite(*Locked, true, false)
				   );
				   if (!TestTrue(TEXT("precondition: the nearer file is locked against reading"), ExclusiveLock.IsValid()))
				   {
					   return;
				   }
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A"));
				   TestFalse(TEXT("invalid"), Style.bIsValid);
				   TestTrue(TEXT("the unreadable file is the source"), FPaths::IsSamePath(Style.SourcePath, Locked));
				   TestEqual(TEXT("the parent file does not apply"), Style.EventGroupGridCells, 4);
			   });

			It(TEXT("Given InheritParentConfig = false in a nearer file when loaded then its parents do not apply"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEventGroupGridCells = 6\nDisableFormat = true\n"));
				   Write(TEXT("A"), TEXT("Version = 1\nInheritParentConfig = false\nBranchPathGapCells = 2\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("only the nearest file applied"), Style.AppliedFiles.Num(), 1);
				   TestEqual(TEXT("parent gap not inherited"), Style.EventGroupGridCells, 4);
				   TestFalse(TEXT("parent DisableFormat not inherited"), Style.bDisableFormat);
				   TestEqual(TEXT("child rule applies"), Style.BranchPathGapCells, 2);
			   });

			It(TEXT("Given a middle file that does not inherit when loading below an inheriting file then the chain stops there"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEventGroupGridCells = 6\nBranchPathGapCells = 1\n"));
				   Write(TEXT("A"), TEXT("Version = 1\nBranchPathGapCells = 3\n"));
				   Write(TEXT("A/B"), TEXT("InheritParentConfig = true\nColumnGap = 256\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B/C"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("two files applied"), Style.AppliedFiles.Num(), 2);
				   TestEqual(TEXT("the root file does not apply"), Style.EventGroupGridCells, 4);
				   TestEqual(TEXT("the middle file applies"), Style.BranchPathGapCells, 3);
				   TestEqual(TEXT("the nearest file applies"), Style.ColumnGap, 256);
			   });

			It(TEXT("Given a file above the stop folder when loaded then it is never read"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEventGroupGridCells = 6\n"));
				   Write(TEXT("Project"), TEXT("InheritParentConfig = true\nBranchPathGapCells = 3\n"));
				   const FString Directory = Folder(TEXT("Project/Content"));
				   IFileManager::Get().MakeDirectory(*Directory, true);
				   const FGraphFormattingStyle Style =
					   FGraphFormattingStyle::LoadForDirectory(Directory, Folder(TEXT("Project")));
				   TestFalse(TEXT("an inheriting chain with no Version above the stop folder is rejected"), Style.bIsValid);
				   TestEqual(TEXT("the file above the stop folder does not apply"), Style.EventGroupGridCells, 4);
			   });
		}
	);

	Describe(
		TEXT("DisableFormat switches formatting off for folders"),
		[this]()
		{
			It(TEXT("Given DisableFormat in a folder when loading it or a subfolder then formatting is off"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   Write(TEXT("Legacy"), TEXT("InheritParentConfig = true\nDisableFormat = true\n"));
				   TestTrue(TEXT("folder"), LoadAt(TEXT("Legacy")).bDisableFormat);
				   TestTrue(TEXT("subfolder"), LoadAt(TEXT("Legacy/Deep/Deeper")).bDisableFormat);
				   TestFalse(TEXT("sibling"), LoadAt(TEXT("Other")).bDisableFormat);
			   });

			It(TEXT("Given a subfolder that sets DisableFormat false when loaded then formatting is back on"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   Write(TEXT("Legacy"), TEXT("InheritParentConfig = true\nDisableFormat = true\n"));
				   Write(TEXT("Legacy/Kept"), TEXT("InheritParentConfig = true\nDisableFormat = false\n"));
				   TestFalse(TEXT("re-enabled"), LoadAt(TEXT("Legacy/Kept")).bDisableFormat);
			   });

			It(TEXT("Given a subfolder file that does not inherit under a disabled folder when loaded then formatting is on"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   Write(TEXT("Legacy"), TEXT("InheritParentConfig = true\nDisableFormat = true\n"));
				   Write(TEXT("Legacy/New"), TEXT("Version = 1\n"));
				   TestFalse(TEXT("a replacing file starts from the defaults"), LoadAt(TEXT("Legacy/New")).bDisableFormat);
			   });
		}
	);

	Describe(
		TEXT("A transient copy reads the style of the graph it was copied from"),
		[this]()
		{
			It(TEXT("Given a style source scope when the copy is loaded then the source folder's file applies until the scope ends"),
			   [this]()
			   {
				   const FString MountRoot = TEXT("/GraphFormatterStyleSourceTest/");
				   FPackageName::RegisterMountPoint(MountRoot, Root + TEXT("/"));
				   Write(TEXT("Folder"), TEXT("Version = 1\nInheritParentConfig = false\nBranchPathGapCells = 3\n"));
				   const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
				   UPackage* SourcePackage = CreatePackage(*(MountRoot + TEXT("Folder/P_") + Suffix));
				   UPackage* CopyPackage = CreatePackage(*(TEXT("/Temp/GraphFormatterStyleSourceTest/P_") + Suffix));
				   const UEdGraph* Source = NewObject<UEdGraph>(SourcePackage, NAME_None, RF_Transient);
				   const UEdGraph* Copy = NewObject<UEdGraph>(CopyPackage, NAME_None, RF_Transient);
				   const FString SourceFile = FPaths::Combine(Folder(TEXT("Folder")), TEXT(".graph-format"));
				   TestTrue(
					   TEXT("the source reads its folder file"),
					   FGraphFormattingStyle::LoadForGraph(*Source).AppliedFiles.Contains(SourceFile)
				   );
				   TestFalse(
					   TEXT("the copy does not read it on its own"),
					   FGraphFormattingStyle::LoadForGraph(*Copy).AppliedFiles.Contains(SourceFile)
				   );
				   {
					   const FGraphFormattingStyle::FScopedStyleSource StyleSource(*Copy, *Source);
					   const FGraphFormattingStyle Redirected = FGraphFormattingStyle::LoadForGraph(*Copy);
					   TestTrue(
						   TEXT("the redirected copy reads the source folder file"),
						   Redirected.AppliedFiles.Contains(SourceFile)
					   );
					   TestEqual(TEXT("the source folder rule applies to the copy"), Redirected.BranchPathGapCells, 3);
				   }
				   TestFalse(
					   TEXT("the redirect ends with the scope"),
					   FGraphFormattingStyle::LoadForGraph(*Copy).AppliedFiles.Contains(SourceFile)
				   );
				   FPackageName::UnRegisterMountPoint(MountRoot, Root + TEXT("/"));
			   });
		}
	);

	Describe(
		TEXT("Measurement rule overrides"),
		[this]()
		{
			It(TEXT("Given an override scope when loaded then the override beats the file and ends with the scope"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEventGroupDataFlow = Ignore\nEventGroupGridCells = 6\n"));
				   {
					   const FGraphFormattingStyle::FScopedRuleOverride Override(TEXT("EventGroupDataFlow = ShiftRight"));
					   const FGraphFormattingStyle Style = LoadAt(TEXT("A"));
					   TestTrue(TEXT("valid"), Style.bIsValid);
					   TestTrue(TEXT("override applied"), Style.bEventGroupDataFlowShiftsRight);
					   TestEqual(TEXT("other file rules kept"), Style.EventGroupGridCells, 6);
				   }
				   TestFalse(TEXT("file value after the scope"), LoadAt(TEXT("A")).bEventGroupDataFlowShiftsRight);
			   });

			It(TEXT("Given nested override scopes when the inner ends then the outer override applies again"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   const FGraphFormattingStyle::FScopedRuleOverride Outer(TEXT("EventGroupGridCells = 5"));
				   {
					   const FGraphFormattingStyle::FScopedRuleOverride Inner(TEXT("EventGroupGridCells = 7"));
					   TestEqual(TEXT("inner"), LoadAt(TEXT("")).EventGroupGridCells, 7);
				   }
				   TestEqual(TEXT("outer"), LoadAt(TEXT("")).EventGroupGridCells, 5);
			   });

			It(TEXT("Given nested override scopes that set the same rule when loaded then the style is valid and the inner value applies"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   const FGraphFormattingStyle::FScopedRuleOverride Outer(TEXT("CellSize = 64"));
				   const FGraphFormattingStyle::FScopedRuleOverride Inner(TEXT("CellSize = 96"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("no notes"), Style.Diagnostics.Num(), 0);
				   TestEqual(TEXT("inner"), Style.CellSize, 96);
			   });

			It(TEXT("Given nested override scopes that both set EntryOrder when loaded then the inner list replaces the outer list"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   const FGraphFormattingStyle::FScopedRuleOverride Outer(TEXT("EntryOrder = ^Event:A$\nEntryOrder = *"));
				   const FGraphFormattingStyle::FScopedRuleOverride Inner(TEXT("EntryOrder = ^Event:B$"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("one band"), Style.EntryOrder.Num(), 1);
				   TestEqual(TEXT("the inner band"), Style.DescribeRule(TEXT("EntryOrder")), FString(TEXT("^Event:B$")));
			   });

			It(TEXT("Given an override that sets EntryOrder over a file that sets it when loaded then the override list replaces the file list"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEntryOrder = ^Event:A$\nEntryOrder = *\n"));
				   const FGraphFormattingStyle::FScopedRuleOverride Override(TEXT("EntryOrder = ^Event:B$"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("one band"), Style.EntryOrder.Num(), 1);
				   TestEqual(TEXT("the override band"), Style.DescribeRule(TEXT("EntryOrder")), FString(TEXT("^Event:B$")));
			   });

			It(TEXT("Given an invalid override when loaded then the style is rejected"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   const FGraphFormattingStyle::FScopedRuleOverride Override(TEXT("EventGroupDataFlow = Sideways"));
				   TestFalse(TEXT("invalid"), LoadAt(TEXT("")).bIsValid);
			   });
		}
	);

	Describe(
		TEXT("Document rules parse"),
		[this]()
		{
			It(TEXT("Given every document rule when loaded then each switch is set"),
			   [this]()
			   {
				   Write(
					   TEXT(""),
					   TEXT("Version = 1\nEventGroupOrder = Lifecycle\nAlignEventGroupBounds = true\nDocumentOrigin = GraphOrigin\n")
						   TEXT("InputLayout = StackBelowReader\nBranchPathGapCells = 4\nColumnReroutes = true\n")
							   TEXT("MaxReroutesPerWire = 16\nEventGroupDataFlow = ShiftRight\nEventGroupMinGapCells = 2\n")
								   TEXT("BoundEventColumn = BeforeBinder\n")
				   );
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("subsection minimum gap"), Style.EventGroupMinGapCells, 2);
				   TestTrue(TEXT("bound events before their binder"), Style.bBoundEventsBeforeBinder);
				   TestTrue(TEXT("lifecycle order"), Style.bLifecycleEventGroupOrder);
				   TestTrue(TEXT("aligned bounds"), Style.AlignEventGroupBounds == EGraphEventGroupAlignment::GroupTop);
				   TestTrue(TEXT("graph origin"), Style.bStartAtGraphOrigin);
				   TestTrue(TEXT("stacked inputs"), Style.bStackInputsBelowReader);
				   TestEqual(TEXT("branch slices"), Style.BranchPathGapCells, 4);
				   TestTrue(TEXT("column reroutes"), Style.bColumnReroutes);
				   TestEqual(TEXT("knot cap"), Style.MaxReroutesPerWire, 16);
				   TestTrue(TEXT("data flow shift"), Style.bEventGroupDataFlowShiftsRight);
			   });

			It(TEXT("Given legacy values when loaded then the switches are off"),
			   [this]()
			   {
				   Write(
					   TEXT(""),
					   TEXT("Version = 1\nEventGroupOrder = Authored\nDocumentOrigin = AuthoredFirstRoot\n")
						   TEXT("InputLayout = AboveAndBelow\nBranchPathGapCells = 0\nEventGroupDataFlow = Ignore\n")
							   TEXT("EventGroupMinGapCells = 0\nBoundEventColumn = Origin\n")
				   );
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("fixed subsection gap"), Style.EventGroupMinGapCells, 0);
				   TestFalse(TEXT("bound events at the origin"), Style.bBoundEventsBeforeBinder);
				   TestFalse(TEXT("authored order"), Style.bLifecycleEventGroupOrder);
				   TestFalse(TEXT("authored anchor"), Style.bStartAtGraphOrigin);
				   TestFalse(TEXT("legacy inputs"), Style.bStackInputsBelowReader);
				   TestEqual(TEXT("slices off"), Style.BranchPathGapCells, 0);
				   TestFalse(TEXT("shared left edge"), Style.bEventGroupDataFlowShiftsRight);
			   });

			It(TEXT("Given LaneBranchReroute when loaded then a shared lane's readers branch where it says"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\n"));
				   Write(TEXT("B"), TEXT("Version = 1\nLaneBranchReroute = NextEntry\n"));
				   Write(TEXT("C"), TEXT("Version = 1\nLaneBranchReroute = Middle\n"));
				   TestTrue(TEXT("previous exit by default"), LoadAt(TEXT("A")).bLaneBranchRerouteAtPreviousExit);
				   const FGraphFormattingStyle NextEntry = LoadAt(TEXT("B"));
				   TestTrue(TEXT("next entry is valid"), NextEntry.bIsValid);
				   TestFalse(TEXT("next entry"), NextEntry.bLaneBranchRerouteAtPreviousExit);
				   TestFalse(TEXT("an unknown value is rejected"), LoadAt(TEXT("C")).bIsValid);
			   });

			It(TEXT("Given LaneReroutes when loaded then a lane keeps the reroutes it says"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\n"));
				   Write(TEXT("B"), TEXT("Version = 1\nLaneReroutes = Branches\n"));
				   Write(TEXT("C"), TEXT("Version = 1\nLaneReroutes = Some\n"));
				   TestFalse(TEXT("every column edge by default"), LoadAt(TEXT("A")).bLaneReroutesAtBranches);
				   const FGraphFormattingStyle Branches = LoadAt(TEXT("B"));
				   TestTrue(TEXT("branches is valid"), Branches.bIsValid);
				   TestTrue(TEXT("branches only"), Branches.bLaneReroutesAtBranches);
				   TestFalse(TEXT("an unknown value is rejected"), LoadAt(TEXT("C")).bIsValid);
			   });

			It(TEXT("Given WireModel when loaded then checks judge the wire shape it says"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\n"));
				   Write(TEXT("B"), TEXT("Version = 1\nWireModel = Straight\n"));
				   Write(TEXT("C"), TEXT("Version = 1\nWireModel = Curved\n"));
				   TestFalse(TEXT("spline by default"), LoadAt(TEXT("A")).bStraightWireModel);
				   const FGraphFormattingStyle Straight = LoadAt(TEXT("B"));
				   TestTrue(TEXT("straight is valid"), Straight.bIsValid);
				   TestTrue(TEXT("straight"), Straight.bStraightWireModel);
				   TestFalse(TEXT("an unknown value is rejected"), LoadAt(TEXT("C")).bIsValid);
			   });

			It(TEXT("Given LaneRowSpacing when loaded then lane rows step by the spacing it says"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\n"));
				   Write(TEXT("B"), TEXT("Version = 1\nLaneRowSpacing = 16\n"));
				   Write(TEXT("C"), TEXT("Version = 1\nLaneRowSpacing = Cell\n"));
				   Write(TEXT("D"), TEXT("Version = 1\nLaneRowSpacing = 0\n"));
				   Write(TEXT("E"), TEXT("Version = 1\nLaneRowSpacing = Pin\n"));
				   TestEqual(TEXT("one cell by default"), LoadAt(TEXT("A")).LaneRowSpacing, 0.0);
				   const FGraphFormattingStyle Units = LoadAt(TEXT("B"));
				   TestTrue(TEXT("units are valid"), Units.bIsValid);
				   TestEqual(TEXT("sixteen units"), Units.LaneRowSpacing, 16.0);
				   const FGraphFormattingStyle Cell = LoadAt(TEXT("C"));
				   TestTrue(TEXT("cell is valid"), Cell.bIsValid);
				   TestEqual(TEXT("cell is one layout cell"), Cell.LaneRowSpacing, 0.0);
				   TestFalse(TEXT("zero units are rejected"), LoadAt(TEXT("D")).bIsValid);
				   TestFalse(TEXT("an unknown value is rejected"), LoadAt(TEXT("E")).bIsValid);
			   });

			It(TEXT("Given a key with named values when loaded then names apply and numbers are rejected"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\n"));
				   Write(
					   TEXT("B"),
					   TEXT("Version = 1\nBranchPathPacking = WholePath\nLaneBundlesFromOneNode = TogetherBelow\n")
						   TEXT("ReserveRowsForDataWires = RowsOnly\n")
				   );
				   Write(
					   TEXT("C"),
					   TEXT("Version = 1\nBranchPathPacking = 1\nLaneBundlesFromOneNode = 1\nReserveRowsForDataWires = 1\n")
				   );
				   Write(TEXT("D"), TEXT("Version = 1\nBranchPathPacking = 3\n"));
				   Write(TEXT("E"), TEXT("Version = 1\nLaneBundlesFromOneNode = Sideways\n"));
				   TestTrue(
					   TEXT("columns by default"), LoadAt(TEXT("A")).BranchPathPacking == EGraphBranchPathPacking::Columns
				   );
				   const FGraphFormattingStyle Named = LoadAt(TEXT("B"));
				   TestTrue(TEXT("names are valid"), Named.bIsValid);
				   TestTrue(TEXT("whole path"), Named.BranchPathPacking == EGraphBranchPathPacking::WholePath);
				   TestTrue(TEXT("together below"), Named.LaneBundlesFromOneNode == EGraphLaneBundles::TogetherBelow);
				   TestTrue(TEXT("rows only"), Named.ReserveRowsForDataWires == EGraphReservedRows::RowsOnly);
				   const FGraphFormattingStyle Numbered = LoadAt(TEXT("C"));
				   TestFalse(TEXT("numbers are rejected"), Numbered.bIsValid);
				   TestEqual(TEXT("each number is reported"), Numbered.Diagnostics.Num(), 3);
				   TestFalse(TEXT("a number with no name is rejected"), LoadAt(TEXT("D")).bIsValid);
				   TestFalse(TEXT("an unknown name is rejected"), LoadAt(TEXT("E")).bIsValid);
			   });

			It(TEXT("Given unit keys when loaded then the settings the layout code reads get the file's values"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\n"));
				   Write(
					   TEXT("B"),
					   TEXT("Version = 1\nCellSize = 64\nCommentPadding = 32\nObstacleClearance = 24\nRouteSearchStep = 16\n")
						   TEXT("ColumnGap = 96\nGenericLayerGap = 120\nGenericAlgorithm = LayerSweep\n")
				   );
				   Write(TEXT("C"), TEXT("Version = 1\nCellSize = 0\n"));
				   UFormatterSettings* Defaults = NewObject<UFormatterSettings>(GetTransientPackage());
				   TestEqual(TEXT("unset keeps the built-in cell"), Defaults->K2LayoutCellSize, LoadAt(TEXT("A")).CellSize);
				   const FGraphFormattingStyle Set = LoadAt(TEXT("B"));
				   TestTrue(TEXT("valid"), Set.bIsValid);
				   UFormatterSettings* Applied = NewObject<UFormatterSettings>(GetTransientPackage());
				   Set.ApplyTo(*Applied);
				   TestEqual(TEXT("cell"), Applied->K2LayoutCellSize, 64);
				   TestEqual(TEXT("padding"), Applied->K2CommentPadding, 32);
				   TestEqual(TEXT("clearance"), Applied->K2ObstacleClearance, 24);
				   TestEqual(TEXT("search step"), Applied->K2RoutingChannelSpacing, 16);
				   TestEqual(TEXT("column gap"), Applied->K2HorizontalSpacing, 96);
				   TestEqual(TEXT("generic layer gap"), Applied->HorizontalSpacing, 120);
				   TestTrue(
					   TEXT("generic algorithm"), Applied->PositioningAlgorithm == EGraphFormatterPositioningAlgorithm::ELayerSweep
				   );
				   TestFalse(TEXT("a zero cell is rejected"), LoadAt(TEXT("C")).bIsValid);
			   });

			It(TEXT("Given PreserveLayoutMethod when loaded then Preserve Human Layout uses the method it says"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\n"));
				   Write(TEXT("B"), TEXT("Version = 1\nPreserveLayoutMethod = MinimalMoves\n"));
				   Write(TEXT("C"), TEXT("Version = 1\nPreserveLayoutMethod = Sometimes\n"));
				   TestTrue(TEXT("rebuild each group by default"), LoadAt(TEXT("A")).bPreserveRebuildsEachGroup);
				   const FGraphFormattingStyle Minimal = LoadAt(TEXT("B"));
				   TestTrue(TEXT("minimal moves is valid"), Minimal.bIsValid);
				   TestFalse(TEXT("minimal moves"), Minimal.bPreserveRebuildsEachGroup);
				   TestFalse(TEXT("an unknown value is rejected"), LoadAt(TEXT("C")).bIsValid);
			   });

			It(TEXT("Given a GraphFormatter.Style console name when looked up then no such console value exists"),
			   [this]()
			   {
				   TestNull(
					   TEXT("GraphFormatter.Style.EventGroupGridCells was removed"),
					   IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Style.EventGroupGridCells"))
				   );
				   TestNull(
					   TEXT("GraphFormatter.Layout.PreserveLayoutUsesReflowRules was removed"),
					   IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Layout.PreserveLayoutUsesReflowRules"))
				   );
			   });

			It(TEXT("Given every key as ShowSettings describes it when loaded then the same values come back"),
			   [this]()
			   {
				   Write(
					   TEXT("A"),
					   TEXT("Version = 1\nReserveRowsForDataWires = On\nLaneBundlesFromOneNode = Together\n")
						   TEXT("BranchPathPacking = WholePath\nCellSize = 96\n")
				   );
				   const FGraphFormattingStyle First = LoadAt(TEXT("A"));
				   FString Contents = TEXT("Version = 1\n");
				   for (const FString& Name : FGraphFormattingStyle::GetRuleNames())
				   {
					   if (Name == TEXT("EntryOrder")) { continue; }
					   Contents += FString::Printf(TEXT("%s = %s\n"), *Name, *First.DescribeRule(Name));
				   }
				   Write(TEXT("B"), Contents);
				   const FGraphFormattingStyle Second = LoadAt(TEXT("B"));
				   TestTrue(TEXT("the described values parse"), Second.bIsValid);
				   for (const FString& Name : FGraphFormattingStyle::GetRuleNames())
				   {
					   TestEqual(*Name, Second.DescribeRule(Name), First.DescribeRule(Name));
				   }
				   const FString Text = Second.DescribeRules();
				   for (const FString& Name : FGraphFormattingStyle::GetRuleNames())
				   {
					   TestTrue(*FString::Printf(TEXT("ShowSettings lists %s"), *Name), Text.Contains(Name + TEXT(" = ")));
				   }
			   });

			It(TEXT("Given out-of-range values when loaded then the style is rejected"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\nBranchPathGapCells = 65\n"));
				   Write(TEXT("B"), TEXT("Version = 1\nMaxReroutesPerWire = 0\n"));
				   Write(TEXT("C"), TEXT("Version = 1\nInputLayout = Sideways\n"));
				   Write(TEXT("D"), TEXT("Version = 1\nEventGroupDataFlow = ShiftLeft\n"));
				   TestFalse(TEXT("slice gap"), LoadAt(TEXT("A")).bIsValid);
				   TestFalse(TEXT("knot cap"), LoadAt(TEXT("B")).bIsValid);
				   TestFalse(TEXT("input layout"), LoadAt(TEXT("C")).bIsValid);
				   TestFalse(TEXT("data flow"), LoadAt(TEXT("D")).bIsValid);
			   });
		}
	);

	Describe(
		TEXT("EntryOrder orders subsections by regex"),
		[this]()
		{
			It(TEXT("Given no EntryOrder when resolving then Begin Tick events End is the order"),
			   [this]()
			   {
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   const int32 Begin = Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveBeginPlay"));
				   const int32 Tick = Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveTick"));
				   const int32 Custom = Style.ResolveEntryPriority(EGraphEntryKind::CustomEvent, TEXT("OnDoor"));
				   const int32 End = Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveEndPlay"));
				   TestTrue(TEXT("Begin before Tick"), Begin < Tick);
				   TestTrue(TEXT("Tick before events"), Tick < Custom);
				   TestTrue(TEXT("events before End"), Custom < End);
			   });

			It(TEXT("Given EntryOrder lines when resolving then the first matching line decides the band"),
			   [this]()
			   {
				   Write(
					   TEXT(""),
					   TEXT("Version = 1\nEntryOrder = ^CustomEvent:Init\nEntryOrder = ^Event:ReceiveBeginPlay$\n")
						   TEXT("EntryOrder = *\nEntryOrder = ^Event:(ReceiveEndPlay|ReceiveDestroyed)$\n")
				   );
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("four bands"), Style.EntryOrder.Num(), 4);
				   const int32 Init = Style.ResolveEntryPriority(EGraphEntryKind::CustomEvent, TEXT("InitDoors"));
				   const int32 Begin = Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveBeginPlay"));
				   const int32 Other = Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveTick"));
				   const int32 End = Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveDestroyed"));
				   TestTrue(TEXT("Init first"), Init < Begin);
				   TestTrue(TEXT("unmatched in the catch-all band"), Begin < Other && Other < End);
			   });

			It(TEXT("Given patterns in another case when resolving then matching ignores case"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEntryOrder = ^event:receivetick$\nEntryOrder = *\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(
					   TEXT("case-insensitive"),
					   Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveTick"))
						   < Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveBeginPlay"))
				   );
			   });

			It(TEXT("Given a custom event named like a native event when resolving then the kind keeps them apart"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEntryOrder = ^Event:ReceiveTick$\nEntryOrder = *\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(
					   TEXT("custom ReceiveTick is not the native Tick"),
					   Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveTick"))
						   < Style.ResolveEntryPriority(EGraphEntryKind::CustomEvent, TEXT("ReceiveTick"))
				   );
			   });

			It(TEXT("Given no catch-all line when resolving then unmatched roots follow every band"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEntryOrder = ^Event:ReceiveEndPlay$\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(
					   TEXT("unmatched after the last band"),
					   Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveEndPlay"))
						   < Style.ResolveEntryPriority(EGraphEntryKind::Event, TEXT("ReceiveBeginPlay"))
				   );
			   });

			It(TEXT("Given a child file with EntryOrder when loaded then it replaces the inherited list"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nEntryOrder = ^Event:A$\nEntryOrder = ^Event:B$\n"));
				   Write(TEXT("Child"), TEXT("InheritParentConfig = true\nEntryOrder = ^Event:B$\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("Child"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("one band"), Style.EntryOrder.Num(), 1);
			   });
		}
	);
}
} // namespace GraphFormatter::StyleDiscoveryTests

#endif
