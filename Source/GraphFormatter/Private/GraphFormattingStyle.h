/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "FormatterSettings.h"

namespace GraphFormatter
{
/**
 * Project-owned formatting policy resolved from Labrador/.graphformatter.
 *
 * Safety and topology invariants intentionally are not configurable. The style file controls
 * aesthetic policy only, in the same spirit as a checked-in .clang-format file.
 */
struct FGraphFormattingStyle
{
	EGraphFormatterK2LayoutMode LayoutMode{ EGraphFormatterK2LayoutMode::FullReflow };
	int32 MinimumColumnGapCells{ 1 };
	int32 MinimumProviderGapCells{ 1 };
	int32 SubsectionGapCells{ 4 };
	bool bRouteWiresOnFormat{ false };
	bool bRequireFixedPoint{ true };
	bool bAllowSequenceInsertion{ false };
	bool bIsValid{ true };
	FString SourcePath;
	TArray<FString> Diagnostics;

	[[nodiscard]]
	static FGraphFormattingStyle Load(const UFormatterSettings& UserSettings);
};
} // namespace GraphFormatter
