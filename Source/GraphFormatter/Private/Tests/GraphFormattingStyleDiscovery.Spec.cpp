/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormattingStyle.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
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
UFormatterSettings* Settings{ nullptr };

FString Folder(const TCHAR* Relative) const { return FPaths::Combine(Root, Relative); }

void Write(const TCHAR* RelativeFolder, const FString& Contents)
{
	const FString Directory = Folder(RelativeFolder);
	IFileManager::Get().MakeDirectory(*Directory, true);
	TestTrue(
		*FString::Printf(TEXT("wrote %s/.graphformatter"), RelativeFolder),
		FFileHelper::SaveStringToFile(Contents, *FPaths::Combine(Directory, TEXT(".graphformatter")))
	);
}

FGraphFormattingStyle LoadAt(const TCHAR* RelativeFolder) const
{
	const FString Directory = Folder(RelativeFolder);
	IFileManager::Get().MakeDirectory(*Directory, true);
	return FGraphFormattingStyle::LoadForDirectory(*Settings, Directory, Root);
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
			Settings = NewObject<UFormatterSettings>(GetTransientPackage());
			Settings->bUseProjectFormattingStyle = true;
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
				   Write(TEXT(""), TEXT("Version = 1\nSubsectionGapCells = 6\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("root gap"), Style.SubsectionGapCells, 6);
				   TestEqual(TEXT("one file applied"), Style.AppliedFiles.Num(), 1);
			   });

			It(TEXT("Given a nearer file without InheritParentConfig when loaded then it replaces its parents"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nSubsectionGapCells = 6\n"));
				   Write(TEXT("A"), TEXT("Version = 1\nBranchSliceGapCells = 2\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("parent gap not inherited"), Style.SubsectionGapCells, 4);
				   TestEqual(TEXT("child rule applies"), Style.BranchSliceGapCells, 2);
				   TestEqual(TEXT("only the nearest file applied"), Style.AppliedFiles.Num(), 1);
			   });

			It(TEXT("Given InheritParentConfig on every level when loaded then files apply farthest first"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nSubsectionGapCells = 6\nBranchSliceGapCells = 1\n"));
				   Write(TEXT("A"), TEXT("InheritParentConfig = true\nBranchSliceGapCells = 3\n"));
				   Write(TEXT("A/B"), TEXT("InheritParentConfig = true\nMinimumColumnGapCells = 2\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A/B/C"));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestEqual(TEXT("root rule"), Style.SubsectionGapCells, 6);
				   TestEqual(TEXT("middle overrides root"), Style.BranchSliceGapCells, 3);
				   TestEqual(TEXT("nearest rule"), Style.MinimumColumnGapCells, 2);
				   TestEqual(TEXT("three files applied"), Style.AppliedFiles.Num(), 3);
				   TestTrue(TEXT("nearest is the source"), Style.SourcePath.Contains(TEXT("A/B")));
			   });

			It(TEXT("Given an inheriting file whose chain has no Version when loaded then the style is rejected"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("InheritParentConfig = true\nSubsectionGapCells = 6\n"));
				   TestFalse(TEXT("invalid"), LoadAt(TEXT("A")).bIsValid);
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

			It(TEXT("Given the project style is switched off when loaded then no file applies"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nDisableFormat = true\n"));
				   Settings->bUseProjectFormattingStyle = false;
				   const FGraphFormattingStyle Style = LoadAt(TEXT("A"));
				   TestEqual(TEXT("no files applied"), Style.AppliedFiles.Num(), 0);
				   TestFalse(TEXT("formatting enabled"), Style.bDisableFormat);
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
		}
	);

	Describe(
		TEXT("Measurement rule overrides"),
		[this]()
		{
			It(TEXT("Given an override scope when loaded then the override beats the file and ends with the scope"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nSubsectionDataFlow = Ignore\nSubsectionGapCells = 6\n"));
				   {
					   const FGraphFormattingStyle::FScopedRuleOverride Override(TEXT("SubsectionDataFlow = ShiftRight"));
					   const FGraphFormattingStyle Style = LoadAt(TEXT("A"));
					   TestTrue(TEXT("valid"), Style.bIsValid);
					   TestTrue(TEXT("override applied"), Style.bShiftSubsectionsForDataFlow);
					   TestEqual(TEXT("other file rules kept"), Style.SubsectionGapCells, 6);
				   }
				   TestFalse(TEXT("file value after the scope"), LoadAt(TEXT("A")).bShiftSubsectionsForDataFlow);
			   });

			It(TEXT("Given nested override scopes when the inner ends then the outer override applies again"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   const FGraphFormattingStyle::FScopedRuleOverride Outer(TEXT("SubsectionGapCells = 5"));
				   {
					   const FGraphFormattingStyle::FScopedRuleOverride Inner(TEXT("SubsectionGapCells = 7"));
					   TestEqual(TEXT("inner"), LoadAt(TEXT("")).SubsectionGapCells, 7);
				   }
				   TestEqual(TEXT("outer"), LoadAt(TEXT("")).SubsectionGapCells, 5);
			   });

			It(TEXT("Given an invalid override when loaded then the style is rejected"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\n"));
				   const FGraphFormattingStyle::FScopedRuleOverride Override(TEXT("SubsectionDataFlow = Sideways"));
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
					   TEXT("Version = 1\nSubsectionOrder = Lifecycle\nAlignSubsectionBounds = true\nDocumentOrigin = GraphOrigin\n")
						   TEXT("InputLayout = StackBelowConsumer\nBranchSliceGapCells = 4\nColumnReroutes = true\n")
							   TEXT("MaxRerouteKnotsPerWire = 16\nSubsectionDataFlow = ShiftRight\n")
				   );
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestTrue(TEXT("lifecycle order"), Style.bLifecycleSubsectionOrder);
				   TestTrue(TEXT("aligned bounds"), Style.bAlignSubsectionBounds);
				   TestTrue(TEXT("graph origin"), Style.bDocumentOrigin);
				   TestTrue(TEXT("stacked inputs"), Style.bStackInputsFromConsumerTop);
				   TestEqual(TEXT("branch slices"), Style.BranchSliceGapCells, 4);
				   TestTrue(TEXT("column reroutes"), Style.bColumnReroutes);
				   TestEqual(TEXT("knot cap"), Style.MaxRerouteKnotsPerWire, 16);
				   TestTrue(TEXT("data flow shift"), Style.bShiftSubsectionsForDataFlow);
			   });

			It(TEXT("Given the earlier input layout name when loaded then inputs still stack"),
			   [this]()
			   {
				   Write(TEXT(""), TEXT("Version = 1\nInputLayout = StackFromConsumerTop\n"));
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestTrue(TEXT("stacked inputs"), Style.bStackInputsFromConsumerTop);
			   });

			It(TEXT("Given legacy values when loaded then the switches are off"),
			   [this]()
			   {
				   Write(
					   TEXT(""),
					   TEXT("Version = 1\nSubsectionOrder = Authored\nDocumentOrigin = AuthoredFirstRoot\n")
						   TEXT("InputLayout = AboveAndBelow\nBranchSliceGapCells = 0\nSubsectionDataFlow = Ignore\n")
				   );
				   const FGraphFormattingStyle Style = LoadAt(TEXT(""));
				   TestTrue(TEXT("valid"), Style.bIsValid);
				   TestFalse(TEXT("authored order"), Style.bLifecycleSubsectionOrder);
				   TestFalse(TEXT("authored anchor"), Style.bDocumentOrigin);
				   TestFalse(TEXT("legacy inputs"), Style.bStackInputsFromConsumerTop);
				   TestEqual(TEXT("slices off"), Style.BranchSliceGapCells, 0);
				   TestFalse(TEXT("shared left edge"), Style.bShiftSubsectionsForDataFlow);
			   });

			It(TEXT("Given out-of-range values when loaded then the style is rejected"),
			   [this]()
			   {
				   Write(TEXT("A"), TEXT("Version = 1\nBranchSliceGapCells = 65\n"));
				   Write(TEXT("B"), TEXT("Version = 1\nMaxRerouteKnotsPerWire = 0\n"));
				   Write(TEXT("C"), TEXT("Version = 1\nInputLayout = Sideways\n"));
				   Write(TEXT("D"), TEXT("Version = 1\nSubsectionDataFlow = ShiftLeft\n"));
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

#endif // WITH_DEV_AUTOMATION_TESTS
