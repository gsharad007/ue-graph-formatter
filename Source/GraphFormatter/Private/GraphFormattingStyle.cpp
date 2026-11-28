/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormattingStyle.h"

#include "EdGraph/EdGraph.h"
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
constexpr TCHAR StyleFileName[] = TEXT(".graphformatter");

/** Per-file parse state; rules themselves accumulate on the shared style. */
struct FFileParseState
{
	FString Path;
	int32 Version{ INDEX_NONE };
	bool bEntryOrderReplaced{ false };
};

[[nodiscard]]
bool ParseBoolean(const FString& Value, bool& OutValue)
{
	if (Value.Equals(TEXT("true"), ESearchCase::IgnoreCase))
	{
		OutValue = true;
		return true;
	}
	if (Value.Equals(TEXT("false"), ESearchCase::IgnoreCase))
	{
		OutValue = false;
		return true;
	}
	return false;
}

[[nodiscard]]
bool ParseCellCount(const FString& Value, const int32 Minimum, int32& OutValue)
{
	if (!Value.IsNumeric()) { return false; }
	const int32 Parsed = FCString::Atoi(*Value);
	if (Parsed < Minimum || Parsed > 64) { return false; }
	OutValue = Parsed;
	return true;
}

/** Parses one of two named values into a boolean; returns false for anything else. */
[[nodiscard]]
bool ParseChoice(const FString& Value, const TCHAR* TrueName, const TCHAR* FalseName, bool& OutValue)
{
	if (Value.Equals(TrueName, ESearchCase::IgnoreCase))
	{
		OutValue = true;
		return true;
	}
	if (Value.Equals(FalseName, ESearchCase::IgnoreCase))
	{
		OutValue = false;
		return true;
	}
	return false;
}

void AddInvalidValue(
	FGraphFormattingStyle& Style, const FFileParseState& File, const int32 LineNumber, const FString& Key, const FString& Value
)
{
	Style.bIsValid = false;
	Style.Diagnostics.Add(
		FString::Printf(TEXT("%s:%d has invalid value '%s' for '%s'."), *File.Path, LineNumber, *Value, *Key)
	);
}

void ParseRule(FGraphFormattingStyle& Style, FFileParseState& File, const int32 LineNumber, const FString& Key, const FString& Value)
{
	const auto Is = [&Key](const TCHAR* Name) { return Key.Equals(Name, ESearchCase::IgnoreCase); };
	bool bParsed = true;
	if (Is(TEXT("Version")))
	{
		bParsed = Value.IsNumeric();
		if (bParsed) { File.Version = FCString::Atoi(*Value); }
	}
	else if (Is(TEXT("InheritParentConfig")))
	{
		bool bIgnored = false;
		bParsed = ParseBoolean(Value, bIgnored);
	}
	else if (Is(TEXT("LayoutMode")))
	{
		bool bCanonical = false;
		bParsed = ParseChoice(Value, TEXT("CanonicalReflow"), TEXT("PreserveHumanLayout"), bCanonical);
		if (bParsed)
		{
			Style.LayoutMode = bCanonical ? EGraphFormatterK2LayoutMode::FullReflow
										  : EGraphFormatterK2LayoutMode::PreserveHumanLayout;
		}
	}
	else if (Is(TEXT("MinimumColumnGapCells"))) { bParsed = ParseCellCount(Value, 1, Style.MinimumColumnGapCells); }
	else if (Is(TEXT("MinimumProviderGapCells"))) { bParsed = ParseCellCount(Value, 1, Style.MinimumProviderGapCells); }
	else if (Is(TEXT("SubsectionGapCells"))) { bParsed = ParseCellCount(Value, 1, Style.SubsectionGapCells); }
	else if (Is(TEXT("RouteWiresOnFormat"))) { bParsed = ParseBoolean(Value, Style.bRouteWiresOnFormat); }
	else if (Is(TEXT("RequireFixedPoint"))) { bParsed = ParseBoolean(Value, Style.bRequireFixedPoint); }
	else if (Is(TEXT("AllowSequenceInsertion"))) { bParsed = ParseBoolean(Value, Style.bAllowSequenceInsertion); }
	else if (Is(TEXT("SubsectionOrder")))
	{
		bParsed = ParseChoice(Value, TEXT("Lifecycle"), TEXT("Authored"), Style.bLifecycleSubsectionOrder);
	}
	else if (Is(TEXT("AlignSubsectionBounds"))) { bParsed = ParseBoolean(Value, Style.bAlignSubsectionBounds); }
	else if (Is(TEXT("DocumentOrigin")))
	{
		bParsed = ParseChoice(Value, TEXT("GraphOrigin"), TEXT("AuthoredFirstRoot"), Style.bDocumentOrigin);
	}
	else if (Is(TEXT("InputLayout")))
	{
		// StackFromConsumerTop is the earlier name of StackBelowConsumer and is still accepted.
		bParsed =
			ParseChoice(Value, TEXT("StackBelowConsumer"), TEXT("AboveAndBelow"), Style.bStackInputsFromConsumerTop)
			|| ParseChoice(Value, TEXT("StackFromConsumerTop"), TEXT("AboveAndBelow"), Style.bStackInputsFromConsumerTop);
	}
	else if (Is(TEXT("BranchSliceGapCells"))) { bParsed = ParseCellCount(Value, 0, Style.BranchSliceGapCells); }
	else if (Is(TEXT("ColumnReroutes"))) { bParsed = ParseBoolean(Value, Style.bColumnReroutes); }
	else if (Is(TEXT("MaxRerouteKnotsPerWire"))) { bParsed = ParseCellCount(Value, 1, Style.MaxRerouteKnotsPerWire); }
	else if (Is(TEXT("SubsectionDataFlow")))
	{
		bParsed = ParseChoice(Value, TEXT("ShiftRight"), TEXT("Ignore"), Style.bShiftSubsectionsForDataFlow);
	}

	else if (Is(TEXT("DisableFormat"))) { bParsed = ParseBoolean(Value, Style.bDisableFormat); }
	else if (Is(TEXT("EntryOrder")))
	{
		bParsed = !Value.IsEmpty();
		if (bParsed)
		{
			// A file that lists its own bands replaces the inherited list instead of appending to it.
			if (!File.bEntryOrderReplaced)
			{
				Style.EntryOrder.Reset();
				File.bEntryOrderReplaced = true;
			}
			FGraphEntryOrderRule& Rule = Style.EntryOrder.AddDefaulted_GetRef();
			Rule.bCatchAll = Value == TEXT("*");
			Rule.Pattern = Value;
		}
	}
	else
	{
		Style.bIsValid = false;
		Style.Diagnostics.Add(FString::Printf(TEXT("%s:%d has unknown rule '%s'."), *File.Path, LineNumber, *Key));
		return;
	}
	if (!bParsed) { AddInvalidValue(Style, File, LineNumber, Key, Value); }
}

[[nodiscard]]
bool SplitRule(const FString& RawLine, FString& OutKey, FString& OutValue, bool& bOutIsBlank)
{
	const FString Line = RawLine.TrimStartAndEnd();
	bOutIsBlank = Line.IsEmpty() || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT(";"));
	if (bOutIsBlank) { return true; }
	if (!Line.Split(TEXT("="), &OutKey, &OutValue)) { return false; }
	OutKey.TrimStartAndEndInline();
	OutValue.TrimStartAndEndInline();
	return true;
}

/** Reads only InheritParentConfig, so the chain can be resolved before any rule is applied. */
[[nodiscard]]
bool InheritsParent(const FString& Contents)
{
	TArray<FString> Lines;
	Contents.ParseIntoArrayLines(Lines, false);
	for (const FString& Line : Lines)
	{
		FString Key;
		FString Value;
		bool bBlank = false;
		bool bInherit = false;
		if (SplitRule(Line, Key, Value, bBlank) && !bBlank
			&& Key.Equals(TEXT("InheritParentConfig"), ESearchCase::IgnoreCase) && ParseBoolean(Value, bInherit))
		{
			return bInherit;
		}
	}
	return false;
}

void ApplyFile(FGraphFormattingStyle& Style, const FString& Path, const FString& Contents, const bool bIsChainBase)
{
	FFileParseState File;
	File.Path = Path;
	TArray<FString> Lines;
	Contents.ParseIntoArrayLines(Lines, false);
	for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
	{
		FString Key;
		FString Value;
		bool bBlank = false;
		if (!SplitRule(Lines[LineIndex], Key, Value, bBlank))
		{
			Style.bIsValid = false;
			Style.Diagnostics.Add(FString::Printf(TEXT("%s:%d must use 'Rule = Value' syntax."), *Path, LineIndex + 1));
			continue;
		}
		if (!bBlank) { ParseRule(Style, File, LineIndex + 1, Key, Value); }
	}
	// The base of the applied chain defines the format version; inheriting files may omit it.
	const bool bVersionRequired = bIsChainBase;
	if ((bVersionRequired || File.Version != INDEX_NONE) && File.Version != SupportedStyleVersion)
	{
		Style.bIsValid = false;
		Style.Diagnostics.Add(
			FString::Printf(
				TEXT("%s uses style version %d; this plugin supports version %d."), *Path, File.Version, SupportedStyleVersion
			)
		);
	}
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
} // namespace

namespace
{
FString& ActiveRuleOverride()
{
	static FString Rules;
	return Rules;
}
} // namespace

FGraphFormattingStyle::FScopedRuleOverride::FScopedRuleOverride(FString Rules)
	: PreviousRules(ActiveRuleOverride())
{
	check(IsInGameThread());
	ActiveRuleOverride() = MoveTemp(Rules);
}

FGraphFormattingStyle::FScopedRuleOverride::~FScopedRuleOverride() { ActiveRuleOverride() = MoveTemp(PreviousRules); }

FGraphFormattingStyle FGraphFormattingStyle::Load(const UFormatterSettings& UserSettings)
{
	const FString ProjectDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	return LoadForDirectory(UserSettings, ProjectDirectory, ProjectDirectory);
}

FGraphFormattingStyle FGraphFormattingStyle::LoadForGraph(const UFormatterSettings& UserSettings, const UEdGraph& Graph)
{
	const FString ProjectDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	const UPackage* Package = Graph.GetOutermost();
	FString Filename;
	if (Package == nullptr || !FPackageName::TryConvertLongPackageNameToFilename(Package->GetName(), Filename))
	{
		return LoadForDirectory(UserSettings, ProjectDirectory, ProjectDirectory);
	}
	return LoadForDirectory(UserSettings, FPaths::GetPath(FPaths::ConvertRelativePathToFull(Filename)), ProjectDirectory);
}

FGraphFormattingStyle FGraphFormattingStyle::LoadForDirectory(
	const UFormatterSettings& UserSettings, const FString& Directory, const FString& StopDirectory
)
{
	FGraphFormattingStyle Style;
	Style.LayoutMode = UserSettings.K2LayoutMode;
	FString Stop = FPaths::ConvertRelativePathToFull(StopDirectory);
	FPaths::NormalizeDirectoryName(Stop);
	Style.SourcePath = FPaths::Combine(Stop, StyleFileName);
	if (!UserSettings.bUseProjectFormattingStyle) { return Style; }

	FString Current = FPaths::ConvertRelativePathToFull(Directory);
	FPaths::NormalizeDirectoryName(Current);
	// Assets outside the project tree (engine content, other mounts) use the project style.
	if (!FPaths::IsSamePath(Current, Stop) && !FPaths::IsUnderDirectory(Current, Stop)) { Current = Stop; }

	struct FCandidate
	{
		FString Path;
		FString Contents;
	};
	TArray<FCandidate> Chain;
	while (true)
	{
		const FString Path = FPaths::Combine(Current, StyleFileName);
		FString Contents;
		if (FPaths::FileExists(Path) && FFileHelper::LoadFileToString(Contents, *Path))
		{
			const bool bInherits = InheritsParent(Contents);
			Chain.Add(FCandidate{ Path, MoveTemp(Contents) });
			if (!bInherits) { break; }
		}
		if (FPaths::IsSamePath(Current, Stop)) { break; }
		const FString Parent = FPaths::GetPath(Current);
		if (Parent.IsEmpty() || FPaths::IsSamePath(Parent, Current)) { break; }
		Current = Parent;
	}

	if (Chain.IsEmpty())
	{
		Style.Diagnostics.Add(
			FString::Printf(TEXT("No GraphFormatter style was found from %s upward; editor settings are in use."), *Directory)
		);
	}
	for (int32 Index = Chain.Num() - 1; Index >= 0; --Index)
	{
		ApplyFile(Style, Chain[Index].Path, Chain[Index].Contents, Index == Chain.Num() - 1);
	}
	if (const FString& Override = ActiveRuleOverride(); !Override.IsEmpty())
	{
		FFileParseState File;
		File.Path = TEXT("<scorecard override>");
		TArray<FString> Lines;
		Override.ParseIntoArrayLines(Lines, false);
		for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
		{
			FString Key;
			FString Value;
			bool bBlank = false;
			if (!SplitRule(Lines[LineIndex], Key, Value, bBlank))
			{
				Style.bIsValid = false;
				Style.Diagnostics.Add(
					FString::Printf(TEXT("%s:%d must use 'Rule = Value' syntax."), *File.Path, LineIndex + 1)
				);
				continue;
			}
			if (!bBlank) { ParseRule(Style, File, LineIndex + 1, Key, Value); }
		}
	}
	if (Style.bAllowSequenceInsertion)
	{
		Style.bIsValid = false;
		Style.Diagnostics.Add(
			TEXT("AllowSequenceInsertion cannot be enabled: formatting is topology-preserving and Sequence insertion is a separate semantic refactor.")
		);
	}
	return Style;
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
		const FRegexPattern Pattern(Rule.Pattern, ERegexPatternFlags::CaseInsensitive);
		FRegexMatcher Matcher(Pattern, Subject);
		if (Matcher.FindNext()) { return (Band + 1) * BandStep; }
	}
	return ((CatchAllBand != INDEX_NONE ? CatchAllBand : EntryOrder.Num()) + 1) * BandStep;
}
} // namespace GraphFormatter
