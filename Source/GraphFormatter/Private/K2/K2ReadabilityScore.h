/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

namespace GraphFormatter::K2
{
struct FReadabilityScoreTerms
{
	int32 ExecutionExecutionCrossings = 0;
	int32 DataExecutionCrossings = 0;
	int32 DataDataCrossings = 0;
	int32 OverlapPairs = 0;
	int32 WiresThroughNodes = 0;
	int32 BackwardExecutionEdges = 0;
	int32 NonStraightPreferredExecutionEdges = 0;
	int32 InsufficientGaps = 0;
	int32 BackwardDataEdges = 0;
	double BackwardDataDistance = 0.0;
	int32 LongWires = 0;
	double InputWireExcessDistance = 0.0;
};

namespace ReadabilityWeights
{
inline constexpr double ExecutionExecutionCrossing = 1.0;
inline constexpr double DataExecutionCrossing = 0.5;
inline constexpr double DataDataCrossing = 0.25;
inline constexpr double NewCrossingPair = 0.05;
inline constexpr double AddedCrossingGrowth = 0.25;
inline constexpr double OverlapPair = 8.0;
inline constexpr double WireThroughNode = 4.0;
inline constexpr double BackwardExecutionEdge = 4.0;
inline constexpr double NonStraightPreferredExecutionEdge = 2.0;
inline constexpr double InsufficientGap = 2.0;
inline constexpr double BackwardDataEdge = 1.5;
inline constexpr double BackwardDataDistancePerCell = 0.25;
inline constexpr double LongWireCells = 12.0;
inline constexpr double LongWire = 1.0;
inline constexpr double InputWireSlackCells = 4.0;
inline constexpr double InputWireExcessPerCell = 0.25;
} // namespace ReadabilityWeights

[[nodiscard]]
double ComputeReadabilityPenalty(const FReadabilityScoreTerms& Terms, double LayoutCellSize);

struct FCrossingTradeoff
{
	bool bApplies = false;
	int32 AddedCrossings = 0;
	int32 NewCrossingPairs = 0;
	double CrossingCost = 0.0;
	double OtherCost = 0.0;
	double Net = 0.0;

	[[nodiscard]]
	bool IsAccepted() const
	{ return !bApplies || Net < 0.0; }

	[[nodiscard]]
	FString Describe() const;
};

[[nodiscard]]
FCrossingTradeoff EvaluateCrossingTradeoff(
	const FReadabilityScoreTerms& Original, const FReadabilityScoreTerms& Candidate, int32 NewCrossingPairs, double LayoutCellSize
);
} // namespace GraphFormatter::K2
