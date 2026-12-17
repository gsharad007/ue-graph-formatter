/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"
#include "FormatterSettings.h"
#include "Internationalization/Regex.h"
#include "Templates/ValueOrError.h"

class UEdGraph;

namespace GraphFormatter
{
enum class EGraphEntryKind : uint8
{
	None,
	Function,
	Event,
	CustomEvent,
	Other,
};

enum class EGraphBranchPathPacking : uint8
{
	WholePath = 0,
	ColumnsAndWires = 1,
	Columns = 2,
};

enum class EGraphLaneBundles : uint8
{
	Off = 0,
	Together = 1,
	TogetherBelow = 2,
};

enum class EGraphReservedRows : uint8
{
	Off = 0,
	On = 1,
	RowsOnly = 2,
};

enum class EGraphEventGroupAlignment : uint8
{
	Off = 0,
	GroupTop = 1,
	EventNode = 2,
};

enum class EGraphWireDrawing : uint8
{
	Editor,
	Straight
};

struct FGraphEntryOrderRule
{
	FString Pattern;
	bool bCatchAll{ false };
	TOptional<FRegexPattern> Compiled;
};

struct FGraphFormattingStyle
{
	EGraphFormatterK2LayoutMode LayoutMode{ EGraphFormatterK2LayoutMode::FullReflow };
	bool bPreserveRebuildsEachGroup{ true };
	int32 CellSize{ 128 };
	int32 ColumnGap{ 160 };
	int32 DataNodeGapCells{ 1 };
	int32 EventGroupGridCells{ 4 };
	bool bKeepExecPinsInLine{ true };
	bool bRouteWiresOnFormat{ false };
	bool bRequireStableResult{ true };
	int32 CrossingReductionSweeps{ 8 };
	int32 WorkBudgetPerPass{ 1000000 };
	int32 CommentPadding{ 64 };
	int32 ObstacleClearance{ 48 };
	int32 RouteSearchStep{ 32 };
	bool bRouteDataWires{ true };
	int32 LongDataWireColumns{ 3 };

	bool bLifecycleEventGroupOrder{ false };
	EGraphEventGroupAlignment AlignEventGroupBounds{ EGraphEventGroupAlignment::Off };
	bool bStartAtGraphOrigin{ false };
	bool bStackInputsBelowReader{ false };
	int32 BranchPathGapCells{ 0 };
	bool bColumnReroutes{ false };
	int32 MaxReroutesPerWire{ 6 };
	bool bLaneBranchRerouteAtPreviousExit{ true };
	bool bLaneReroutesAtBranches{ false };
	bool bReplaceAuthoredReroutes{ false };
	bool bEventGroupDataFlowShiftsRight{ false };
	int32 EventGroupMinGapCells{ 0 };
	bool bBoundEventsBeforeBinder{ false };
	bool bBoundEventsFollowBinder{ true };
	bool bStraightWireModel{ false };
	double LaneRowSpacing{ 0.0 };

	bool bBranchPathClearsOverlapsOnly{ true };
	EGraphBranchPathPacking BranchPathPacking{ EGraphBranchPathPacking::Columns };
	bool bJoinedNodesOnMainLineSide{ true };
	bool bUnwiredExecInputBesideReader{ true };
	bool bEndNodesOnPinRows{ true };
	bool bNestedCommentsGrowParents{ true };
	bool bCommentSplitSkipsRerouteOnlyParts{ true };
	bool bAuthoredRerouteStaysInComment{ true };
	int32 LaneMaxDistanceCells{ 16 };
	bool bLaneEndsAtPreviousColumn{ true };
	bool bWiresFromOnePinShareLane{ true };
	bool bSharedLaneSingleSide{ true };
	bool bNearMissWireTakesLane{ true };
	bool bLaneEndsWithCornerReroute{ true };
	bool bCornerClimbInColumnGap{ true };
	bool bLaneClearsOnlyNearReroutes{ false };
	bool bLaneClimbsToUpperReaders{ false };
	EGraphLaneBundles LaneBundlesFromOneNode{ EGraphLaneBundles::Off };
	EGraphReservedRows ReserveRowsForDataWires{ EGraphReservedRows::Off };
	EGraphWireDrawing WireDrawing{ EGraphWireDrawing::Editor };

	TArray<FGraphEntryOrderRule> EntryOrder;

	EGraphFormatterPositioningAlgorithm GenericAlgorithm{ EGraphFormatterPositioningAlgorithm::EFastAndSimpleMethodMedian };
	int32 GenericLayerGap{ 100 };
	int32 GenericNodeGap{ 80 };
	int32 GenericCommentPadding{ 45 };
	int32 GenericCrossingReductionSweeps{ 10 };
	bool bGenericGroupBlueprintInputs{ true };
	double GenericInputGroupSpacingScale{ 0.314 };

	bool bDisableFormat{ false };
	bool bIsValid{ true };
	FString SourcePath;
	TArray<FString> AppliedFiles;
	TArray<FString> Diagnostics;
	TMap<FString, FString> RuleSources;

	void ApplyTo(UFormatterSettings& Settings) const;

	[[nodiscard]]
	FString DescribeRules() const;

	[[nodiscard]]
	static TArray<FString> GetRuleNames();

	[[nodiscard]]
	FString DescribeRule(const FString& Key) const;

	[[nodiscard]]
	static FGraphFormattingStyle Load();

	[[nodiscard]]
	static FGraphFormattingStyle LoadForGraph(const UEdGraph& Graph);

	[[nodiscard]]
	static FGraphFormattingStyle LoadForDirectory(const FString& Directory, const FString& StopDirectory);

	[[nodiscard]]
	int32 ResolveEntryPriority(EGraphEntryKind Kind, const FString& Name) const;

	class FScopedRuleOverride
	{
	public:
		explicit FScopedRuleOverride(const FString& Rules);
		~FScopedRuleOverride();
		FScopedRuleOverride(const FScopedRuleOverride&) = delete;
		FScopedRuleOverride& operator=(const FScopedRuleOverride&) = delete;

	private:
		uint64 Id{ 0 };
	};

	class FScopedStyleSource
	{
	public:
		FScopedStyleSource(const UEdGraph& Copy, const UEdGraph& Source);
		~FScopedStyleSource();
		FScopedStyleSource(const FScopedStyleSource&) = delete;
		FScopedStyleSource& operator=(const FScopedStyleSource&) = delete;

	private:
		uint64 Id{ 0 };
	};
};

enum class EStyleSettingsScope : uint8
{
	Folder,
	ActiveGraph,
	ProjectDefaults,
};

struct FStyleSettingsTarget
{
	FString Directory;
	EStyleSettingsScope Scope{ EStyleSettingsScope::ProjectDefaults };
};

[[nodiscard]]
TValueOrError<FStyleSettingsTarget, FString> ChooseStyleSettingsTarget(
	TConstArrayView<FString> Arguments, const TOptional<FString>& ActiveGraphDirectory, const FString& ProjectDirectory
);

[[nodiscard]]
FString DescribeStyleSettingsTarget(const FStyleSettingsTarget& Target);
} // namespace GraphFormatter
