/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

namespace GraphFormatter::K2
{
/**
 * The soft readability terms of one layout. Hard defects (new overlaps, new wires under nodes,
 * backward or bent execution, sub-cell gaps) are rejected by their own gates; here they only
 * credit a candidate that removes them. Layout area is deliberately absent: a wider or taller
 * layout is not worse.
 */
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
	/** Rendered wires longer than ReadabilityWeights::LongWireCells. Penalty only, not a trade-off term. */
	int32 LongWires = 0;
	/** Sum over input wires of their pin distance beyond InputWireSlackCells. Penalty only. */
	double InputWireExcessDistance = 0.0;
};

/** Weights in "one backward data wire = 1.5" units. Untuned; see Docs/READABILITY_SCORE.md. */
namespace ReadabilityWeights
{
inline constexpr double ExecutionExecutionCrossing = 1.0;
inline constexpr double DataExecutionCrossing = 0.5;
inline constexpr double DataDataCrossing = 0.25;
/** A crossing swapped for a different one at equal count: neutral, but never free. */
inline constexpr double NewCrossingPair = 0.05;
/** The crossing cost of a change grows by this fraction per crossing it adds. */
inline constexpr double AddedCrossingGrowth = 0.25;
inline constexpr double OverlapPair = 8.0;
inline constexpr double WireThroughNode = 4.0;
inline constexpr double BackwardExecutionEdge = 4.0;
inline constexpr double NonStraightPreferredExecutionEdge = 2.0;
inline constexpr double InsufficientGap = 2.0;
inline constexpr double BackwardDataEdge = 1.5;
inline constexpr double BackwardDataDistancePerCell = 0.25;
/** A wire is long when its rendered length exceeds this many layout cells (the scorecard's threshold). */
inline constexpr double LongWireCells = 12.0;
inline constexpr double LongWire = 1.0;
/** A stacked input may sit this far from its reader's pin before it costs anything. */
inline constexpr double InputWireSlackCells = 4.0;
inline constexpr double InputWireExcessPerCell = 0.25;
} // namespace ReadabilityWeights

/**
 * Lower is better. Linear, so it ranks layouts; the gate uses EvaluateCrossingTradeoff. Long wires
 * and input distance count here but are not crossing trade-off terms: a wider canonical layout must
 * not need to pay for its length with fewer crossings.
 */
[[nodiscard]]
double ComputeReadabilityPenalty(const FReadabilityScoreTerms& Terms, double LayoutCellSize);

struct FCrossingTradeoff
{
	/** False when the candidate neither adds nor substitutes a crossing; other gates decide. */
	bool bApplies = false;
	int32 AddedCrossings = 0;
	int32 NewCrossingPairs = 0;
	/** Weighted crossing change; positive when crossings were added. */
	double CrossingCost = 0.0;
	/** Weighted change of every other term; negative when the candidate improves them. */
	double OtherCost = 0.0;
	double Net = 0.0;

	/** A crossing is accepted only when the rest of the layout pays for it. */
	[[nodiscard]]
	bool IsAccepted() const
	{ return !bApplies || Net < 0.0; }

	[[nodiscard]]
	FString Describe() const;
};

/**
 * Crossings are a soft cost, never an outright rejection. A candidate that adds or substitutes
 * crossings is accepted when its other readability gains outweigh them; the cost of added
 * crossings grows with their number, so many crossings rarely pay off.
 */
[[nodiscard]]
FCrossingTradeoff EvaluateCrossingTradeoff(
	const FReadabilityScoreTerms& Original, const FReadabilityScoreTerms& Candidate, int32 NewCrossingPairs, double LayoutCellSize
);
} // namespace GraphFormatter::K2
