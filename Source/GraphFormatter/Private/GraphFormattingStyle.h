/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "FormatterSettings.h"

class UEdGraph;

namespace GraphFormatter
{
/** How an entry point is classified when matching EntryOrder patterns ("Kind:Name"). */
enum class EGraphEntryKind : uint8
{
	None,
	Function,
	Event,
	CustomEvent,
	Other,
};

/** One EntryOrder line: a case-insensitive regex, or the catch-all "*" band. */
struct FGraphEntryOrderRule
{
	FString Pattern;
	bool bCatchAll{ false };
};

/**
 * Project-owned formatting policy resolved from .graphformatter files.
 *
 * Lookup mirrors .clang-format: the nearest file between an asset's folder and the project
 * directory applies. A file with InheritParentConfig = true is applied over the next file up;
 * otherwise it replaces the parents entirely. DisableFormat = true turns formatting off for its
 * folder and every subfolder that does not re-enable it.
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

	// Document rules (Docs/DOCUMENT_LAYOUT_RULES.md). All default to the legacy behaviour.
	bool bLifecycleSubsectionOrder{ false };
	bool bAlignSubsectionBounds{ false };
	bool bDocumentOrigin{ false };
	bool bStackInputsFromConsumerTop{ false };
	int32 BranchSliceGapCells{ 0 };
	bool bColumnReroutes{ false };
	/** Zero keeps the per-user K2MaxGeneratedKnots setting. */
	int32 MaxRerouteKnotsPerWire{ 0 };
	/** SubsectionDataFlow = ShiftRight: a subsection moves right of data it reads from another one. */
	bool bShiftSubsectionsForDataFlow{ false };
	/** Ordered lifecycle bands; empty uses the built-in Begin, Tick, events, End order. */
	TArray<FGraphEntryOrderRule> EntryOrder;

	bool bDisableFormat{ false };
	bool bIsValid{ true };
	/** The nearest file that was applied; the project path when none was found. */
	FString SourcePath;
	/** Every file applied, farthest first. */
	TArray<FString> AppliedFiles;
	TArray<FString> Diagnostics;

	/** Resolves the style for the project directory itself. */
	[[nodiscard]]
	static FGraphFormattingStyle Load(const UFormatterSettings& UserSettings);

	/** Resolves the style for the folder that contains the graph's asset; transient graphs use the project style. */
	[[nodiscard]]
	static FGraphFormattingStyle LoadForGraph(const UFormatterSettings& UserSettings, const UEdGraph& Graph);

	/** Resolves the style for Directory, searching upward but never above StopDirectory. */
	[[nodiscard]]
	static FGraphFormattingStyle LoadForDirectory(
		const UFormatterSettings& UserSettings, const FString& Directory, const FString& StopDirectory
	);

	/**
	 * Lifecycle priority for a subsection root. With EntryOrder rules, the first matching line's
	 * band wins (case-insensitive regex against "Kind:Name"); unmatched roots use the "*" band or
	 * follow every band. Without rules, the built-in lifecycle order applies.
	 */
	[[nodiscard]]
	int32 ResolveEntryPriority(EGraphEntryKind Kind, const FString& Name) const;

	/**
	 * Measurement only: while alive, Rules ("Rule = Value" lines) are applied after every resolved
	 * style chain, so a scorecard run can compare one rule without editing checked-in files. Game
	 * thread only; scopes nest and restore the previous override.
	 */
	class FScopedRuleOverride
	{
	public:
		explicit FScopedRuleOverride(FString Rules);
		~FScopedRuleOverride();
		FScopedRuleOverride(const FScopedRuleOverride&) = delete;
		FScopedRuleOverride& operator=(const FScopedRuleOverride&) = delete;

	private:
		FString PreviousRules;
	};
};
} // namespace GraphFormatter
