/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

namespace GraphFormatter::K2
{
struct FCommentFrameSpacing
{
	double Padding = 0.0;
	double Grid = 0.0;
	double Cell = 0.0;
};

enum class EEnclosureCounting : uint8
{
	Ignore,
	Count,
};

struct FCommentFrameShift
{
	double Line = 0.0;
	double Delta = 0.0;
};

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

[[nodiscard]]
FBox2D MakeCommentFrame(TConstArrayView<FBox2D> MemberBoxes, double Padding, double Grid);

[[nodiscard]]
TArray<TArray<int32>> SplitCommentSlices(
	TConstArrayView<FBox2D> NodeBoxes,
	TConstArrayView<EEnclosureCounting> Counting,
	TConstArrayView<int32> Members,
	const FCommentFrameSpacing& Spacing
);

[[nodiscard]]
TOptional<FCommentFrameShift> FindCommentFrameShift(
	TConstArrayView<FBox2D> NodeBoxes, TConstArrayView<TArray<int32>> Groups, const FCommentFrameSpacing& Spacing
);

[[nodiscard]]
TOptional<FCommentFrameSideShift> FindCommentFrameSideShift(
	TConstArrayView<FBox2D> NodeBoxes,
	TConstArrayView<int32> NodeBands,
	TConstArrayView<TArray<int32>> Groups,
	const FCommentFrameSpacing& Spacing
);
} // namespace GraphFormatter::K2
