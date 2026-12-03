/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

namespace GraphFormatter::K2
{
/** Space to open between two comment boxes: everything whose top is at or below Line moves down by Delta. */
struct FCommentFrameShift
{
	double Line = 0.0;
	double Delta = 0.0;
};

/** Space to open between two comment boxes side by side: MovedNodes move right by Delta. */
struct FCommentFrameSideShift
{
	double Line = 0.0;
	double Delta = 0.0;
	double BandTop = 0.0;
	double BandBottom = 0.0;
	int32 KeptGroup = INDEX_NONE;
	int32 PushedGroup = INDEX_NONE;
	TArray<int32> MovedNodes;
};

/** The box a comment draws around its members: their bounds plus Padding, snapped outward to Grid. */
[[nodiscard]]
FBox2D MakeCommentFrame(TConstArrayView<FBox2D> MemberBoxes, double Padding, double Grid);

/**
 * The comment split rule. Members sorted by top start a new slice where the gap to every member above
 * is at least SliceGap; neighbouring slices join again when one box around both encloses no more
 * counted non-members than a box around each. Returns the slices when they enclose fewer counted
 * non-members than one box around every member, otherwise one slice with every member. Counted[i]
 * says whether NodeBoxes[i] is counted when it is not a member.
 */
[[nodiscard]]
TArray<TArray<int32>> SplitCommentSlices(
	TConstArrayView<FBox2D> NodeBoxes,
	TConstArrayView<bool> Counted,
	TConstArrayView<int32> Members,
	double Padding,
	double Grid,
	double SliceGap
);

/**
 * Finds the highest pair of comment boxes that overlap or touch, and whose members one horizontal
 * line separates: every member of the upper comment starts above the lower box's top edge. Groups
 * list member indices into NodeBoxes; groups that share a member (nested comments) are skipped.
 * Delta is whole Cells and leaves at least one Grid step between the boxes. Returns nothing when no
 * pair qualifies.
 */
[[nodiscard]]
TOptional<FCommentFrameShift> FindCommentFrameShift(
	TConstArrayView<FBox2D> NodeBoxes, TConstArrayView<TArray<int32>> Groups, double Padding, double Grid, double Cell
);

/**
 * Finds the leftmost pair of overlapping comment boxes that a vertical cut can separate. Line is the
 * right box's left edge. The rows of the pair are the Y range of every node that shares a band
 * (NodeBands, e.g. layout component; INDEX_NONE or an empty view means none) with a member of either
 * comment. Every node in those rows that starts at or right of Line moves right by Delta, except the
 * left comment's members. Delta is whole Cells and leaves one Grid step between the boxes. A pair is
 * skipped when a moved node would land on a node that stays, when a third comment would have members
 * on both sides of the cut (unless it holds both comments), or when a new box overlap would appear.
 * When those rows are refused, the rows of the two comment boxes alone are tried.
 */
[[nodiscard]]
TOptional<FCommentFrameSideShift> FindCommentFrameSideShift(
	TConstArrayView<FBox2D> NodeBoxes,
	TConstArrayView<int32> NodeBands,
	TConstArrayView<TArray<int32>> Groups,
	double Padding,
	double Grid,
	double Cell
);
} // namespace GraphFormatter::K2
