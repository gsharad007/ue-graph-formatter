/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class SGraphEditor;
class UEdGraph;
class UEdGraphNode;
class UEdGraphNode_Comment;

namespace GraphFormatter
{
struct FGraphFormattingStyle;
} // namespace GraphFormatter

namespace GraphFormatter::K2Layout
{
struct FGraphSnapshot;
struct FLayoutPlan;
} // namespace GraphFormatter::K2Layout

namespace GraphFormatter::K2
{
struct FGraphGeometrySnapshot;

enum class EExecutionRootKind : uint8
{
	NotRoot,
	Root,
};

[[nodiscard]]
EExecutionRootKind ClassifyExecutionRoot(const UEdGraphNode& Node);

[[nodiscard]]
TArray<const UEdGraphNode_Comment*> CommentsInStableOrder(const UEdGraph& Graph);

[[nodiscard]]
TOptional<K2Layout::FGraphSnapshot> SnapshotAtPlannedPositions(
	const K2Layout::FGraphSnapshot& Snapshot, const K2Layout::FLayoutPlan& Plan
);

enum class EK2WireRouting : uint8
{
	Keep,
	Route,
};

enum class EK2FormatStatus : uint8
{
	Formatted,
	NoChanges,
	UnsupportedGraph,
	InvalidGeometry,
	LayoutFailed,
};

enum class EK2FallbackOutcome : uint8
{
	NotTried,
	Adopted,
	Rejected,
	BudgetExhausted,
};

enum class EK2TransactionOwner : uint8
{
	Format,
	Caller,
};

struct FK2FormatResult
{
	EK2FormatStatus Status = EK2FormatStatus::NoChanges;
	int32 MovedNodeCount = 0;
	int32 ResizedCommentCount = 0;
	int32 CreatedCommentCount = 0;
	int32 RoutedWireCount = 0;
	int32 CreatedKnotCount = 0;
	int32 SkippedRerouteWireCount = 0;
	int32 PlannedRerouteWireCount = 0;
	int32 RemovedKnotCount = 0;
	EK2FallbackOutcome ConservativeFallback = EK2FallbackOutcome::NotTried;
	int32 FallbackEvaluatedStepCount = 0;
	bool bSafetyRejected = false;
	bool bCallerMustRollBack = false;
	FString Message;
	TArray<FString> Diagnostics;
	TOptional<double> AuthoredReadabilityPenalty;
	TOptional<double> PlannedReadabilityPenalty;
	TOptional<double> FormattedReadabilityPenalty;
	TOptional<int32> StartWiresUnderNodes;
	TOptional<int32> WiresUnderNodesBeforeCleanup;

	[[nodiscard]]
	bool ScoresWorseThanAuthored() const;
	TMap<FName, FVector2D> PrimaryCandidatePositions;

	[[nodiscard]]
	bool WasModified() const noexcept
	{
		return MovedNodeCount > 0 || ResizedCommentCount > 0 || CreatedCommentCount > 0 || CreatedKnotCount > 0
			|| RemovedKnotCount > 0;
	}
};

class FK2GraphFormatter
{
public:
	[[nodiscard]]
	static bool CanFormat(const UEdGraph& Graph, const TSet<UEdGraphNode*>& Scope);

	[[nodiscard]]
	static FK2FormatResult Format(
		SGraphEditor& GraphEditor,
		UEdGraph& Graph,
		const FGraphGeometrySnapshot& Geometry,
		const TSet<UEdGraphNode*>& Scope,
		EK2WireRouting WireRouting
	);

	[[nodiscard]]
	static FK2FormatResult Format(
		UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry, const TSet<UEdGraphNode*>& Scope, EK2WireRouting WireRouting
	);

private:
	using FAbsorbedCommentMembers = TMap<const UEdGraphNode*, TSet<const UEdGraphNode*>>;

	struct FFormatRequest
	{
		SGraphEditor* GraphEditor = nullptr;
		UEdGraph* Graph = nullptr;
		const FGraphGeometrySnapshot* Geometry = nullptr;
		const TSet<UEdGraphNode*>* Scope = nullptr;
		EK2WireRouting WireRouting = EK2WireRouting::Keep;
		const FAbsorbedCommentMembers* AbsorbedMembers = nullptr;
		int32 MembershipPass = 0;
		const TMap<UEdGraphNode*, FVector2D>* TidyPinnedPositions = nullptr;
		const FGraphFormattingStyle* Style = nullptr;
		EK2TransactionOwner TransactionOwner = EK2TransactionOwner::Format;
	};

	class FFormatRun;

	[[nodiscard]]
	static FK2FormatResult FormatWithRerouteCleanup(
		SGraphEditor* GraphEditor,
		UEdGraph& Graph,
		const FGraphGeometrySnapshot& Geometry,
		const TSet<UEdGraphNode*>& Scope,
		EK2WireRouting WireRouting,
		const FGraphFormattingStyle& Style
	);

	[[nodiscard]]
	static FK2FormatResult FormatInternal(const FFormatRequest& Request);
};
} // namespace GraphFormatter::K2
