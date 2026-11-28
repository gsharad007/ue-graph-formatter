/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2ReadabilityScore.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

namespace GraphFormatter::K2::ReadabilityScoreTests
{
constexpr double Cell = 128.0;

BEGIN_DEFINE_SPEC(
	FK2ReadabilityScoreSpec,
	"Project.Unit Tests.GraphFormatter.K2Readability.CrossingTradeoff",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
FReadabilityScoreTerms Original;

FCrossingTradeoff Compare(const FReadabilityScoreTerms& Candidate, const int32 NewCrossingPairs = 0) const
{ return EvaluateCrossingTradeoff(Original, Candidate, NewCrossingPairs, Cell); }
END_DEFINE_SPEC(FK2ReadabilityScoreSpec)

void FK2ReadabilityScoreSpec::Define()
{
	BeforeEach(
		[this]()
		{
			Original = FReadabilityScoreTerms();
			Original.DataExecutionCrossings = 3;
			Original.DataDataCrossings = 2;
			Original.BackwardDataEdges = 2;
			Original.BackwardDataDistance = 6.0 * Cell;
		}
	);

	It(TEXT("Given no crossing change when compared then the crossing tradeoff does not apply"),
	   [this]()
	   {
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.BackwardDataEdges = 3;
		   const FCrossingTradeoff Tradeoff = Compare(Candidate);
		   TestFalse(TEXT("no crossing was added or substituted"), Tradeoff.bApplies);
		   TestTrue(TEXT("other gates decide the layout"), Tradeoff.IsAccepted());
	   });

	It(TEXT("Given one added data-over-exec crossing that removes a backward data wire then the layout is accepted"),
	   [this]()
	   {
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.DataExecutionCrossings += 1;
		   Candidate.BackwardDataEdges -= 1;
		   Candidate.BackwardDataDistance -= 3.0 * Cell;
		   const FCrossingTradeoff Tradeoff = Compare(Candidate, 1);
		   TestTrue(TEXT("the tradeoff applies"), Tradeoff.bApplies);
		   TestTrue(TEXT("the crossing costs something"), Tradeoff.CrossingCost > 0.0);
		   TestTrue(TEXT("the forward data gain pays for one crossing"), Tradeoff.IsAccepted());
	   });

	It(TEXT("Given two layouts that differ only by one crossing then the layout without it scores better"),
	   [this]()
	   {
		   FReadabilityScoreTerms WithCrossing = Original;
		   WithCrossing.DataExecutionCrossings += 1;
		   TestTrue(
			   TEXT("the crossing layout has the higher penalty"),
			   ComputeReadabilityPenalty(WithCrossing, Cell) > ComputeReadabilityPenalty(Original, Cell)
		   );
		   TestFalse(TEXT("a crossing that buys nothing is not selected"), Compare(WithCrossing, 1).IsAccepted());
	   });

	It(TEXT("Given many added crossings for one backward data fix then the original layout is kept"),
	   [this]()
	   {
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.DataExecutionCrossings += 6;
		   Candidate.BackwardDataEdges -= 1;
		   Candidate.BackwardDataDistance -= 3.0 * Cell;
		   const FCrossingTradeoff Tradeoff = Compare(Candidate, 6);
		   TestFalse(TEXT("six crossings cost more than one forward data wire"), Tradeoff.IsAccepted());
	   });

	It(TEXT("Given more added crossings then each extra crossing costs more than the one before"),
	   [this]()
	   {
		   FReadabilityScoreTerms One = Original;
		   One.DataExecutionCrossings += 1;
		   FReadabilityScoreTerms Six = Original;
		   Six.DataExecutionCrossings += 6;
		   const double OneCost = Compare(One, 1).CrossingCost;
		   const double SixCost = Compare(Six, 6).CrossingCost;
		   TestTrue(TEXT("six crossings cost more than six single crossings"), SixCost > 6.0 * OneCost);
	   });

	It(TEXT("Given each crossing kind then exec over exec costs most and data over data least"),
	   [this]()
	   {
		   FReadabilityScoreTerms ExecExec = Original;
		   ExecExec.ExecutionExecutionCrossings += 1;
		   FReadabilityScoreTerms DataExec = Original;
		   DataExec.DataExecutionCrossings += 1;
		   FReadabilityScoreTerms DataData = Original;
		   DataData.DataDataCrossings += 1;
		   const double ExecExecCost = Compare(ExecExec, 1).CrossingCost;
		   const double DataExecCost = Compare(DataExec, 1).CrossingCost;
		   const double DataDataCost = Compare(DataData, 1).CrossingCost;
		   TestTrue(TEXT("exec over exec costs more than data over exec"), ExecExecCost > DataExecCost);
		   TestTrue(TEXT("data over exec costs more than data over data"), DataExecCost > DataDataCost);
	   });

	It(TEXT("Given a crossing added to clear a wire from under a node then the layout is accepted"),
	   [this]()
	   {
		   Original.WiresThroughNodes = 1;
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.ExecutionExecutionCrossings += 1;
		   Candidate.WiresThroughNodes = 0;
		   TestTrue(TEXT("a visible crossing beats a hidden wire"), Compare(Candidate, 1).IsAccepted());
	   });

	It(TEXT("Given a crossing swapped for another at equal count then it needs a real gain"),
	   [this]()
	   {
		   const FCrossingTradeoff Neutral = Compare(Original, 1);
		   TestTrue(TEXT("a substituted crossing applies the tradeoff"), Neutral.bApplies);
		   TestFalse(TEXT("a pure substitution is not selected"), Neutral.IsAccepted());

		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.BackwardDataEdges -= 1;
		   Candidate.BackwardDataDistance -= Cell;
		   TestTrue(TEXT("a substitution with a gain is selected"), Compare(Candidate, 1).IsAccepted());
	   });

	It(TEXT("Given crossings removed then the change is a net gain"),
	   [this]()
	   {
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.DataExecutionCrossings -= 2;
		   const FCrossingTradeoff Tradeoff = Compare(Candidate);
		   TestTrue(TEXT("removing crossings has negative cost"), Tradeoff.CrossingCost < 0.0);
		   TestTrue(TEXT("the change is accepted"), Tradeoff.IsAccepted());
	   });

	It(TEXT("Given a long wire then the penalty is higher by its weight"),
	   [this]()
	   {
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.LongWires = 1;
		   TestEqual(
			   TEXT("one long wire costs one unit"),
			   ComputeReadabilityPenalty(Candidate, Cell),
			   ComputeReadabilityPenalty(Original, Cell) + ReadabilityWeights::LongWire
		   );
	   });

	It(TEXT("Given an input far from its reader then the penalty grows with the excess distance"),
	   [this]()
	   {
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.InputWireExcessDistance = 8.0 * Cell;
		   TestEqual(
			   TEXT("eight excess cells cost eight times the per-cell weight"),
			   ComputeReadabilityPenalty(Candidate, Cell),
			   ComputeReadabilityPenalty(Original, Cell) + 8.0 * ReadabilityWeights::InputWireExcessPerCell
		   );
	   });

	It(TEXT("Given shorter wires and closer inputs then they do not pay for an added crossing"),
	   [this]()
	   {
		   Original.LongWires = 10;
		   Original.InputWireExcessDistance = 100.0 * Cell;
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.DataExecutionCrossings += 1;
		   Candidate.LongWires = 0;
		   Candidate.InputWireExcessDistance = 0.0;
		   TestFalse(TEXT("length is a penalty term, not a crossing tradeoff term"), Compare(Candidate, 1).IsAccepted());
	   });

	It(TEXT("Given a rejected tradeoff then the reason names the counts"),
	   [this]()
	   {
		   FReadabilityScoreTerms Candidate = Original;
		   Candidate.DataExecutionCrossings += 2;
		   const FString Reason = Compare(Candidate, 2).Describe();
		   TestTrue(TEXT("the reason says crossings were added"), Reason.Contains(TEXT("adds 2 crossing")));
		   TestTrue(TEXT("the reason gives the net score"), Reason.Contains(TEXT("net")));
	   });
}
} // namespace GraphFormatter::K2::ReadabilityScoreTests

#endif
