/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormattingStyle.h"

#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace GraphFormatter
{
namespace
{
constexpr int32 SupportedStyleVersion = 1;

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
bool ParsePositiveCellCount(const FString& Value, int32& OutValue)
{
	if (!Value.IsNumeric()) { return false; }
	const int32 Parsed = FCString::Atoi(*Value);
	if (Parsed < 1 || Parsed > 64) { return false; }
	OutValue = Parsed;
	return true;
}

void AddInvalidValue(FGraphFormattingStyle& Style, const int32 LineNumber, const FString& Key, const FString& Value)
{
	Style.bIsValid = false;
	Style.Diagnostics.Add(
		FString::Printf(TEXT("%s:%d has invalid value '%s' for '%s'."), *Style.SourcePath, LineNumber, *Value, *Key)
	);
}

void ParseRule(FGraphFormattingStyle& Style, const int32 LineNumber, const FString& Key, const FString& Value, int32& ParsedVersion)
{
	if (Key.Equals(TEXT("Version"), ESearchCase::IgnoreCase))
	{
		if (!Value.IsNumeric())
		{
			AddInvalidValue(Style, LineNumber, Key, Value);
			return;
		}
		ParsedVersion = FCString::Atoi(*Value);
		return;
	}
	if (Key.Equals(TEXT("LayoutMode"), ESearchCase::IgnoreCase))
	{
		if (Value.Equals(TEXT("CanonicalReflow"), ESearchCase::IgnoreCase))
		{
			Style.LayoutMode = EGraphFormatterK2LayoutMode::FullReflow;
			return;
		}
		if (Value.Equals(TEXT("PreserveHumanLayout"), ESearchCase::IgnoreCase))
		{
			Style.LayoutMode = EGraphFormatterK2LayoutMode::PreserveHumanLayout;
			return;
		}
		AddInvalidValue(Style, LineNumber, Key, Value);
		return;
	}
	if (Key.Equals(TEXT("MinimumColumnGapCells"), ESearchCase::IgnoreCase))
	{
		if (!ParsePositiveCellCount(Value, Style.MinimumColumnGapCells))
		{
			AddInvalidValue(Style, LineNumber, Key, Value);
		}
		return;
	}
	if (Key.Equals(TEXT("MinimumProviderGapCells"), ESearchCase::IgnoreCase))
	{
		if (!ParsePositiveCellCount(Value, Style.MinimumProviderGapCells))
		{
			AddInvalidValue(Style, LineNumber, Key, Value);
		}
		return;
	}
	if (Key.Equals(TEXT("SubsectionGapCells"), ESearchCase::IgnoreCase))
	{
		if (!ParsePositiveCellCount(Value, Style.SubsectionGapCells))
		{
			AddInvalidValue(Style, LineNumber, Key, Value);
		}
		return;
	}
	if (Key.Equals(TEXT("RouteWiresOnFormat"), ESearchCase::IgnoreCase))
	{
		if (!ParseBoolean(Value, Style.bRouteWiresOnFormat)) { AddInvalidValue(Style, LineNumber, Key, Value); }
		return;
	}
	if (Key.Equals(TEXT("RequireFixedPoint"), ESearchCase::IgnoreCase))
	{
		if (!ParseBoolean(Value, Style.bRequireFixedPoint)) { AddInvalidValue(Style, LineNumber, Key, Value); }
		return;
	}
	if (Key.Equals(TEXT("AllowSequenceInsertion"), ESearchCase::IgnoreCase))
	{
		if (!ParseBoolean(Value, Style.bAllowSequenceInsertion)) { AddInvalidValue(Style, LineNumber, Key, Value); }
		return;
	}

	Style.bIsValid = false;
	Style.Diagnostics.Add(FString::Printf(TEXT("%s:%d has unknown rule '%s'."), *Style.SourcePath, LineNumber, *Key));
}
} // namespace

FGraphFormattingStyle FGraphFormattingStyle::Load(const UFormatterSettings& UserSettings)
{
	FGraphFormattingStyle Style;
	Style.LayoutMode = UserSettings.K2LayoutMode;
	Style.SourcePath = FPaths::Combine(FPaths::ProjectDir(), TEXT(".graphformatter"));
	if (!UserSettings.bUseProjectFormattingStyle) { return Style; }

	FString Contents;
	if (!FFileHelper::LoadFileToString(Contents, *Style.SourcePath))
	{
		Style.Diagnostics.Add(
			FString::Printf(TEXT("No project GraphFormatter style was found at %s; editor settings are in use."), *Style.SourcePath)
		);
		return Style;
	}

	int32 ParsedVersion = INDEX_NONE;
	TArray<FString> Lines;
	Contents.ParseIntoArrayLines(Lines, false);
	for (int32 LineIndex = 0; LineIndex < Lines.Num(); ++LineIndex)
	{
		FString Line = Lines[LineIndex].TrimStartAndEnd();
		if (Line.IsEmpty() || Line.StartsWith(TEXT("#")) || Line.StartsWith(TEXT(";"))) { continue; }

		FString Key;
		FString Value;
		if (!Line.Split(TEXT("="), &Key, &Value))
		{
			Style.bIsValid = false;
			Style.Diagnostics.Add(
				FString::Printf(TEXT("%s:%d must use 'Rule = Value' syntax."), *Style.SourcePath, LineIndex + 1)
			);
			continue;
		}
		ParseRule(Style, LineIndex + 1, Key.TrimStartAndEnd(), Value.TrimStartAndEnd(), ParsedVersion);
	}

	if (ParsedVersion != SupportedStyleVersion)
	{
		Style.bIsValid = false;
		Style.Diagnostics.Add(
			FString::Printf(
				TEXT("%s uses style version %d; this plugin supports version %d."), *Style.SourcePath, ParsedVersion, SupportedStyleVersion
			)
		);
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
} // namespace GraphFormatter
