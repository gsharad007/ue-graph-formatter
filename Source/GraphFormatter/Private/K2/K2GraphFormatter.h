/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class SGraphEditor;
class UEdGraph;
class UEdGraphNode;
class UFormatterSettings;

namespace GraphFormatter::K2
{
struct FGraphGeometrySnapshot;

enum class EK2FormatStatus : uint8
{
	Formatted,
	NoChanges,
	UnsupportedGraph,
	InvalidGeometry,
	LayoutFailed,
};

struct FK2FormatResult
{
	EK2FormatStatus Status = EK2FormatStatus::NoChanges;
	int32 MovedNodeCount = 0;
	int32 ResizedCommentCount = 0;
	/** Comments added by splitting one whose members ended up in separate slices (Document). */
	int32 CreatedCommentCount = 0;
	int32 RoutedWireCount = 0;
	int32 CreatedKnotCount = 0;
	int32 SkippedRerouteWireCount = 0;
	bool bSafetyRejected = false;
	FString Message;
	TArray<FString> Diagnostics;
	/**
	 * Measurement only: the full layout's node positions, by node object name, before the safety
	 * gate judged it. Names survive DuplicateObject; node GUIDs do not.
	 */
	TMap<FName, FVector2D> PrimaryCandidatePositions;

	[[nodiscard]]
	bool WasModified() const noexcept
	{ return MovedNodeCount > 0 || ResizedCommentCount > 0 || CreatedCommentCount > 0 || CreatedKnotCount > 0; }
};

/** Bridges measured Blueprint graph state to the deterministic, engine-independent K2 layout core. */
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
		bool bRouteWires,
		const UFormatterSettings& Settings
	);

	/**
	 * Formats a graph without an attached Slate editor. This is intended for commandlets and
	 * transient automation-test copies; it performs the same atomic layout work but has no
	 * editor selection to preserve.
	 */
	[[nodiscard]]
	static FK2FormatResult Format(
		UEdGraph& Graph,
		const FGraphGeometrySnapshot& Geometry,
		const TSet<UEdGraphNode*>& Scope,
		bool bRouteWires,
		const UFormatterSettings& Settings
	);

private:
	/** Nodes a comment grows around during planning, by comment; read as members on a re-plan. */
	using FAbsorbedCommentMembers = TMap<const UEdGraphNode*, TSet<const UEdGraphNode*>>;

	[[nodiscard]]
	static FK2FormatResult FormatInternal(
		SGraphEditor* GraphEditor,
		UEdGraph& Graph,
		const FGraphGeometrySnapshot& Geometry,
		const TSet<UEdGraphNode*>& Scope,
		bool bRouteWires,
		const UFormatterSettings& Settings,
		const FAbsorbedCommentMembers& AbsorbedMembers,
		int32 MembershipPass,
		const TMap<UEdGraphNode*, FVector2D>* TidyPinnedPositions = nullptr
	);
};
} // namespace GraphFormatter::K2
