/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2ReadabilityScore.h"

namespace GraphFormatter::K2
{
namespace
{
[[nodiscard]]
double WeightedCrossings(const double ExecutionExecution, const double DataExecution, const double DataData)
{
	return ExecutionExecution * ReadabilityWeights::ExecutionExecutionCrossing
		 + DataExecution * ReadabilityWeights::DataExecutionCrossing + DataData * ReadabilityWeights::DataDataCrossing;
}

[[nodiscard]]
double WeightedOtherTerms(
	const double OverlapPairs,
	const double WiresThroughNodes,
	const double BackwardExecutionEdges,
	const double NonStraightPreferredExecutionEdges,
	const double InsufficientGaps,
	const double BackwardDataEdges,
	const double BackwardDataCells
)
{
	return OverlapPairs * ReadabilityWeights::OverlapPair + WiresThroughNodes * ReadabilityWeights::WireThroughNode
		 + BackwardExecutionEdges * ReadabilityWeights::BackwardExecutionEdge
		 + NonStraightPreferredExecutionEdges * ReadabilityWeights::NonStraightPreferredExecutionEdge
		 + InsufficientGaps * ReadabilityWeights::InsufficientGap + BackwardDataEdges * ReadabilityWeights::BackwardDataEdge
		 + BackwardDataCells * ReadabilityWeights::BackwardDataDistancePerCell;
}
} // namespace

double ComputeReadabilityPenalty(const FReadabilityScoreTerms& Terms, const double LayoutCellSize)
{
	const double Cell = FMath::Max(1.0, LayoutCellSize);
	return WeightedCrossings(Terms.ExecutionExecutionCrossings, Terms.DataExecutionCrossings, Terms.DataDataCrossings)
		 + WeightedOtherTerms(
			   Terms.OverlapPairs,
			   Terms.WiresThroughNodes,
			   Terms.BackwardExecutionEdges,
			   Terms.NonStraightPreferredExecutionEdges,
			   Terms.InsufficientGaps,
			   Terms.BackwardDataEdges,
			   Terms.BackwardDataDistance / Cell
		 )
		 + Terms.LongWires * ReadabilityWeights::LongWire
		 + Terms.InputWireExcessDistance / Cell * ReadabilityWeights::InputWireExcessPerCell;
}

FString FCrossingTradeoff::Describe() const
{
	return FString::Printf(
		TEXT(
			"it adds %d crossing(s) and %d new crossing pair(s) (crossing cost %.2f) for a readability change of %.2f "
			"(net %.2f; a crossing needs a net gain)"
		),
		AddedCrossings,
		NewCrossingPairs,
		CrossingCost,
		OtherCost,
		Net
	);
}

FCrossingTradeoff EvaluateCrossingTradeoff(
	const FReadabilityScoreTerms& Original,
	const FReadabilityScoreTerms& Candidate,
	const int32 NewCrossingPairs,
	const double LayoutCellSize
)
{
	FCrossingTradeoff Tradeoff;
	const int32 ExecutionExecutionDelta = Candidate.ExecutionExecutionCrossings - Original.ExecutionExecutionCrossings;
	const int32 DataExecutionDelta = Candidate.DataExecutionCrossings - Original.DataExecutionCrossings;
	const int32 DataDataDelta = Candidate.DataDataCrossings - Original.DataDataCrossings;
	Tradeoff.AddedCrossings = FMath::Max(0, ExecutionExecutionDelta) + FMath::Max(0, DataExecutionDelta)
							+ FMath::Max(0, DataDataDelta);
	Tradeoff.NewCrossingPairs = FMath::Max(0, NewCrossingPairs);
	Tradeoff.bApplies = Tradeoff.AddedCrossings > 0 || Tradeoff.NewCrossingPairs > 0;

	const double Added = WeightedCrossings(
		FMath::Max(0, ExecutionExecutionDelta), FMath::Max(0, DataExecutionDelta), FMath::Max(0, DataDataDelta)
	);
	const double Removed = WeightedCrossings(
		FMath::Max(0, -ExecutionExecutionDelta), FMath::Max(0, -DataExecutionDelta), FMath::Max(0, -DataDataDelta)
	);
	const double Growth = 1.0 + ReadabilityWeights::AddedCrossingGrowth * Tradeoff.AddedCrossings;
	Tradeoff.CrossingCost = Added * Growth - Removed + Tradeoff.NewCrossingPairs * ReadabilityWeights::NewCrossingPair;

	const double Cell = FMath::Max(1.0, LayoutCellSize);
	Tradeoff.OtherCost = WeightedOtherTerms(
		Candidate.OverlapPairs - Original.OverlapPairs,
		Candidate.WiresThroughNodes - Original.WiresThroughNodes,
		Candidate.BackwardExecutionEdges - Original.BackwardExecutionEdges,
		Candidate.NonStraightPreferredExecutionEdges - Original.NonStraightPreferredExecutionEdges,
		Candidate.InsufficientGaps - Original.InsufficientGaps,
		Candidate.BackwardDataEdges - Original.BackwardDataEdges,
		(Candidate.BackwardDataDistance - Original.BackwardDataDistance) / Cell
	);
	Tradeoff.Net = Tradeoff.CrossingCost + Tradeoff.OtherCost;
	return Tradeoff;
}
} // namespace GraphFormatter::K2
