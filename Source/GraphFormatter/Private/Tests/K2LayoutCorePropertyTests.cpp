/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2LayoutCore.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"

namespace GraphFormatter::K2Layout::PropertyTests
{
namespace
{
constexpr int32 PropertySeed = 20261212;
constexpr double PropertyTolerance = 0.001;

constexpr int32 ProviderSetCount = 400;
constexpr int32 MinimumProviders = 3;
constexpr int32 MaximumProviders = 7;
constexpr int32 UnpositionedOneIn = 3;
constexpr int32 AuthoredRowCount = 4;
constexpr double AuthoredRowStep = 50.0;

constexpr int32 ShiftSetCount = 300;
constexpr int32 MinimumGroups = 2;
constexpr int32 MaximumGroups = 8;
constexpr int32 ConstraintOneIn = 3;
constexpr double ShiftCell = 128.0;
constexpr double DistanceStep = 32.0;
constexpr int32 MinimumDistanceSteps = -8;
constexpr int32 MaximumDistanceSteps = 12;

constexpr int32 LayerPairCount = 300;
constexpr int32 MaximumSegments = 12;
constexpr int32 MaximumLayerOrder = 4;
constexpr int32 MinimumPortOrder = -2;
constexpr int32 MaximumPortOrder = 2;
constexpr int32 RepeatSegmentOneIn = 4;

struct FProviderSet
{
	TArray<FString> Keys;
	TArray<TOptional<double>> AuthoredYs;

	[[nodiscard]]
	FProviderTieKey At(const int32 Index) const
	{ return FProviderTieKey{ Keys[Index], AuthoredYs[Index] }; }

	[[nodiscard]]
	FString Describe() const
	{
		FString Text;
		for (int32 Index = 0; Index < Keys.Num(); ++Index)
		{
			const FString Y = AuthoredYs[Index].IsSet() ? FString::Printf(TEXT("%.0f"), *AuthoredYs[Index]) : TEXT("none");
			Text += FString::Printf(TEXT("%s(Y %s) "), *Keys[Index], *Y);
		}
		return Text.TrimEnd();
	}
};

[[nodiscard]]
FProviderSet MakeRandomProviderSet(FRandomStream& Random)
{
	FProviderSet Set;
	const int32 Count = Random.RandRange(MinimumProviders, MaximumProviders);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		Set.Keys.Add(FString::Printf(TEXT("P%d"), Index));
		const bool bUnpositioned = Random.RandRange(0, UnpositionedOneIn - 1) == 0;
		Set.AuthoredYs.Add(
			bUnpositioned ? TOptional<double>()
						  : TOptional<double>(AuthoredRowStep * Random.RandRange(0, AuthoredRowCount - 1))
		);
	}
	return Set;
}

enum class EPairOrder : uint8
{
	Ordered,
	Incomparable,
};

[[nodiscard]]
EPairOrder PairOrderOf(const FProviderTieKey& A, const FProviderTieKey& B)
{ return ProviderTieLess(A, B) || ProviderTieLess(B, A) ? EPairOrder::Ordered : EPairOrder::Incomparable; }

[[nodiscard]]
TOptional<FString> PairViolation(const FProviderSet& Set, const int32 A, const int32 B)
{
	if (ProviderTieLess(Set.At(A), Set.At(A))) { return FString::Printf(TEXT("%s is less than itself"), *Set.Keys[A]); }
	if (ProviderTieLess(Set.At(A), Set.At(B)) && ProviderTieLess(Set.At(B), Set.At(A)))
	{
		return FString::Printf(TEXT("%s and %s are each less than the other"), *Set.Keys[A], *Set.Keys[B]);
	}
	return {};
}

[[nodiscard]]
TOptional<FString> TripleViolation(const FProviderSet& Set, const int32 A, const int32 B, const int32 C)
{
	const FProviderTieKey Left = Set.At(A);
	const FProviderTieKey Middle = Set.At(B);
	const FProviderTieKey Right = Set.At(C);
	if (ProviderTieLess(Left, Middle) && ProviderTieLess(Middle, Right) && !ProviderTieLess(Left, Right))
	{
		return FString::Printf(
			TEXT("%s < %s < %s but not %s < %s"), *Set.Keys[A], *Set.Keys[B], *Set.Keys[C], *Set.Keys[A], *Set.Keys[C]
		);
	}
	const bool bChainIncomparable = PairOrderOf(Left, Middle) == EPairOrder::Incomparable
								 && PairOrderOf(Middle, Right) == EPairOrder::Incomparable;
	if (bChainIncomparable && PairOrderOf(Left, Right) == EPairOrder::Ordered)
	{
		return FString::Printf(
			TEXT("%s ~ %s ~ %s but %s and %s are ordered"), *Set.Keys[A], *Set.Keys[B], *Set.Keys[C], *Set.Keys[A], *Set.Keys[C]
		);
	}
	return {};
}

[[nodiscard]]
TOptional<FString> StrictWeakOrderViolation(const FProviderSet& Set)
{
	const int32 Count = Set.Keys.Num();
	for (int32 A = 0; A < Count; ++A)
	{
		for (int32 B = 0; B < Count; ++B)
		{
			if (TOptional<FString> Violation = PairViolation(Set, A, B)) { return Violation; }
			for (int32 C = 0; C < Count; ++C)
			{
				if (TOptional<FString> Violation = TripleViolation(Set, A, B, C)) { return Violation; }
			}
		}
	}
	return {};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutProviderTieOrderPropertyTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Providers.PropertyTieOrderIsStrictWeak",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutProviderTieOrderPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRandomStream Random(PropertySeed);
	for (int32 SetIndex = 0; SetIndex < ProviderSetCount; ++SetIndex)
	{
		const FProviderSet Set = MakeRandomProviderSet(Random);
		const TOptional<FString> Violation = StrictWeakOrderViolation(Set);
		if (!Violation.IsSet()) { continue; }
		AddError(
			FString::Printf(TEXT("set %d (seed %d): %s; providers %s"), SetIndex, PropertySeed, **Violation, *Set.Describe())
		);
		return true;
	}
	return true;
}

struct FShiftCase
{
	int32 GroupCount{ 0 };
	TArray<int32> TopologicalOrder;
	TArray<FShiftConstraint> Constraints;

	[[nodiscard]]
	FString Describe() const
	{
		FString Text = FString::Printf(TEXT("%d groups:"), GroupCount);
		for (const FShiftConstraint& Constraint : Constraints)
		{
			Text += FString::Printf(TEXT(" %d->%d %.0f;"), Constraint.Source, Constraint.Target, Constraint.Distance);
		}
		return Text;
	}
};

[[nodiscard]]
TArray<int32> ShuffledGroups(FRandomStream& Random, const int32 Count)
{
	TArray<int32> Order;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		Order.Add(Index);
	}
	for (int32 Index = Count - 1; Index > 0; --Index)
	{
		Order.Swap(Index, Random.RandRange(0, Index));
	}
	return Order;
}

[[nodiscard]]
FShiftConstraint MakeRandomConstraint(FRandomStream& Random, const int32 Source, const int32 Target)
{
	const double Distance = DistanceStep * Random.RandRange(MinimumDistanceSteps, MaximumDistanceSteps);
	return FShiftConstraint{ Source, Target, Distance };
}

[[nodiscard]]
FShiftCase MakeRandomAcyclicShiftCase(FRandomStream& Random)
{
	FShiftCase Case;
	Case.GroupCount = Random.RandRange(MinimumGroups, MaximumGroups);
	Case.TopologicalOrder = ShuffledGroups(Random, Case.GroupCount);
	for (int32 Earlier = 0; Earlier < Case.GroupCount; ++Earlier)
	{
		for (int32 Later = Earlier + 1; Later < Case.GroupCount; ++Later)
		{
			if (Random.RandRange(0, ConstraintOneIn - 1) != 0) { continue; }
			Case.Constraints.Add(MakeRandomConstraint(Random, Case.TopologicalOrder[Earlier], Case.TopologicalOrder[Later]));
		}
	}
	for (int32 Index = Case.Constraints.Num() - 1; Index > 0; --Index)
	{
		Case.Constraints.Swap(Index, Random.RandRange(0, Index));
	}
	return Case;
}

[[nodiscard]]
double SnapShiftUp(const double Value)
{ return FMath::CeilToDouble(Value / ShiftCell) * ShiftCell; }

[[nodiscard]]
TArray<double> LongestPathShifts(const FShiftCase& Case)
{
	TArray<double> Shifts;
	Shifts.Init(0.0, Case.GroupCount);
	for (const int32 Group : Case.TopologicalOrder)
	{
		for (const FShiftConstraint& Constraint : Case.Constraints)
		{
			if (Constraint.Target != Group) { continue; }
			Shifts[Group] = FMath::Max(Shifts[Group], SnapShiftUp(Shifts[Constraint.Source] + Constraint.Distance));
		}
	}
	return Shifts;
}

[[nodiscard]]
TOptional<FString> ShiftViolation(const FShiftCase& Case, const FShiftSolution& Solution)
{
	if (Solution.State != EShiftSolveState::Settled) { return FString(TEXT("an acyclic set is not reported settled")); }
	if (Solution.Shifts.Num() != Case.GroupCount) { return FString(TEXT("the solution has the wrong group count")); }
	for (const FShiftConstraint& Constraint : Case.Constraints)
	{
		if (Solution.Shifts[Constraint.Target] + PropertyTolerance < Solution.Shifts[Constraint.Source] + Constraint.Distance)
		{
			return FString::Printf(TEXT("constraint %d->%d is not satisfied"), Constraint.Source, Constraint.Target);
		}
	}
	const TArray<double> Expected = LongestPathShifts(Case);
	for (int32 Group = 0; Group < Case.GroupCount; ++Group)
	{
		if (!FMath::IsNearlyEqual(Solution.Shifts[Group], Expected[Group], PropertyTolerance))
		{
			return FString::Printf(
				TEXT("group %d shift %.0f differs from the longest path %.0f"), Group, Solution.Shifts[Group], Expected[Group]
			);
		}
	}
	return {};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutAcyclicShiftPropertyTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Shifts.PropertyAcyclicSolutionIsLongestPath",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutAcyclicShiftPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRandomStream Random(PropertySeed);
	for (int32 CaseIndex = 0; CaseIndex < ShiftSetCount; ++CaseIndex)
	{
		const FShiftCase Case = MakeRandomAcyclicShiftCase(Random);
		const FShiftSolution Solution = SolveShiftConstraints(Case.Constraints, Case.GroupCount, ShiftCell);
		const TOptional<FString> Violation = ShiftViolation(Case, Solution);
		if (!Violation.IsSet()) { continue; }
		AddError(FString::Printf(TEXT("case %d (seed %d): %s; %s"), CaseIndex, PropertySeed, **Violation, *Case.Describe()));
		return true;
	}
	return true;
}

[[nodiscard]]
int32 CompareEndpoint(const int32 OrderA, const int32 PortA, const int32 OrderB, const int32 PortB)
{
	if (OrderA != OrderB) { return OrderA < OrderB ? -1 : 1; }
	if (PortA != PortB) { return PortA < PortB ? -1 : 1; }
	return 0;
}

[[nodiscard]]
int64 PairwiseCrossings(const TArray<FLayerSegment>& Segments)
{
	int64 Crossings = 0;
	for (int32 Left = 0; Left < Segments.Num(); ++Left)
	{
		for (int32 Right = Left + 1; Right < Segments.Num(); ++Right)
		{
			const FLayerSegment& A = Segments[Left];
			const FLayerSegment& B = Segments[Right];
			const int32 SourceOrder = CompareEndpoint(A.SourceOrder, A.SourcePort, B.SourceOrder, B.SourcePort);
			const int32 TargetOrder = CompareEndpoint(A.TargetOrder, A.TargetPort, B.TargetOrder, B.TargetPort);
			Crossings += SourceOrder * TargetOrder < 0 ? 1 : 0;
		}
	}
	return Crossings;
}

[[nodiscard]]
TArray<FLayerSegment> MakeRandomLayerPair(FRandomStream& Random)
{
	TArray<FLayerSegment> Segments;
	const int32 Count = Random.RandRange(0, MaximumSegments);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		if (!Segments.IsEmpty() && Random.RandRange(0, RepeatSegmentOneIn - 1) == 0)
		{
			const FLayerSegment Repeated = Segments[Random.RandRange(0, Segments.Num() - 1)];
			Segments.Add(Repeated);
			continue;
		}
		Segments.Add(
			FLayerSegment{
				Random.RandRange(0, MaximumLayerOrder),
				Random.RandRange(MinimumPortOrder, MaximumPortOrder),
				Random.RandRange(0, MaximumLayerOrder),
				Random.RandRange(MinimumPortOrder, MaximumPortOrder),
			}
		);
	}
	return Segments;
}

[[nodiscard]]
FString DescribeSegments(const TArray<FLayerSegment>& Segments)
{
	FString Text;
	for (const FLayerSegment& Segment : Segments)
	{
		Text += FString::Printf(
			TEXT("(%d.%d->%d.%d) "), Segment.SourceOrder, Segment.SourcePort, Segment.TargetOrder, Segment.TargetPort
		);
	}
	return Text.TrimEnd();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutCrossingCountPropertyTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Crossings.PropertyCountMatchesPairwise",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutCrossingCountPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRandomStream Random(PropertySeed);
	for (int32 PairIndex = 0; PairIndex < LayerPairCount; ++PairIndex)
	{
		const TArray<FLayerSegment> Segments = MakeRandomLayerPair(Random);
		const int64 Expected = PairwiseCrossings(Segments);
		const int64 Counted = CountLayerCrossings(Segments);
		if (Counted == Expected) { continue; }
		AddError(
			FString::Printf(
				TEXT("layer pair %d (seed %d): counted %lld crossings, pairwise %lld; segments %s"),
				PairIndex,
				PropertySeed,
				Counted,
				Expected,
				*DescribeSegments(Segments)
			)
		);
		return true;
	}
	return true;
}
} // namespace
} // namespace GraphFormatter::K2Layout::PropertyTests

#endif
