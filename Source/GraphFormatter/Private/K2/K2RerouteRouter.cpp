/*---------------------------------------------------------------------------------------------
 * Copyright (c) Howaajin. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2RerouteRouter.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "GraphFormatterChoices.h"

#include "HAL/IConsoleManager.h"
#include "K2/K2Geometry.h"
#include "K2/K2PackageDirtyState.h"
#include "K2Node_Knot.h"
#include "Misc/Crc.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"

namespace GraphFormatter::K2
{
namespace
{
constexpr TCHAR GeneratedRerouteMetadataKey[] = TEXT("GraphFormatter.GeneratedReroute");
constexpr TCHAR GeneratedTapsMetadataKey[] = TEXT("GraphFormatter.Taps");
constexpr int32 MaxChannelCandidateCount = 24;
constexpr double PreferredRouteBonus = 1.0e7;
constexpr double ParallelCrowdingPenalty = 1.0e8;
constexpr double CrossingPenalty = 1.0e10;
[[nodiscard]]
constexpr double AddedCrossingCost(const int32 AddedCrossings)
{ return CrossingPenalty * AddedCrossings * (1.0 + 0.25 * AddedCrossings); }
constexpr double SegmentOverlapPenalty = 1.0e12;
constexpr double KnotSegmentPenalty = 1.0e13;
constexpr double KnotCollisionPenalty = 1.0e14;
constexpr double SplineFlatteningTolerance = 0.5;
constexpr int32 MaximumSplineSubdivisionDepth = 12;
constexpr double MinimumParallelCosine = 0.9396926207859084;

TAutoConsoleVariable<FString> CVarDebugRouteTrace(
	TEXT("GraphFormatter.Debug.RouteTrace"),
	TEXT(""),
	TEXT("Debug: a wire whose stable key contains this text reports every route candidate and why it was rejected. Empty (default) is off.")
);

enum class ESegmentPairs : uint8
{
	Check,
	Skip
};

enum class ECandidateCleanup : uint8
{
	Simplify,
	KeepCollinear
};

enum class ERouteRequirement : uint8
{
	Optional,
	Required
};

enum class EDirectWireCondition : uint8
{
	ForwardAndClear,
	ObstructedOrBackward
};

enum class EPinLinkReplacement : uint8
{
	Keep,
	MayReplace
};

enum class ESourceLinkReplacement : uint8
{
	Keep,
	ReplaceExclusive
};

enum class EMergeInputs : uint8
{
	Forbid,
	Allow
};

enum class ETopologyRestoration : uint8
{
	Intact,
	Failed
};

enum class EComparisonBudget : uint8
{
	Within,
	Exhausted,
};

struct FRoutePlanningBudget
{
	int32 RemainingComparisons = 0;
	bool bExhausted = false;
	bool bSkipFarPairs = false;

	explicit FRoutePlanningBudget(const int32 InComparisonBudget)
		: RemainingComparisons(FMath::Max(0, InComparisonBudget))
	{
	}

	[[nodiscard]]
	EComparisonBudget ChargeOneComparison()
	{
		if (RemainingComparisons <= 0)
		{
			bExhausted = true;
			return EComparisonBudget::Exhausted;
		}
		--RemainingComparisons;
		return EComparisonBudget::Within;
	}
};

struct FRouteGeometry
{
	TArray<FVector2D> RenderedPoints;
	TArray<FBox2D> KnotBounds;
	FBox2D RenderedBounds = FBox2D(EForceInit::ForceInit);
	FBox2D InteractionBounds = FBox2D(EForceInit::ForceInit);
	double RenderedLength = 0.0;
};

struct FReservedRoute
{
	FString StableKey;
	const UEdGraphPin* OutputPin = nullptr;
	const UEdGraphPin* InputPin = nullptr;
	TArray<FVector2D> Points;
	TArray<FBox2D> KnotBounds;
	FBox2D Bounds = FBox2D(EForceInit::ForceInit);
	FBox2D InteractionBounds = FBox2D(EForceInit::ForceInit);
	bool bExecution = false;
	bool bExistingGeneratedRoute = false;
};

struct FSegmentInteraction
{
	bool bIntersects = false;
	bool bCollinear = false;
	double CollinearOverlap = 0.0;
	FVector2D Intersection = FVector2D::ZeroVector;
};

double Snap(const double Value, const double GridSize)
{ return GridSize > UE_DOUBLE_SMALL_NUMBER ? FMath::GridSnap(Value, GridSize) : Value; }

double PointLineDistanceSquared(const FVector2D& Point, const FVector2D& Start, const FVector2D& End)
{
	const FVector2D Segment = End - Start;
	const double SegmentLengthSquared = Segment.SquaredLength();
	if (SegmentLengthSquared <= UE_DOUBLE_SMALL_NUMBER) { return FVector2D::DistSquared(Point, Start); }
	const double Alpha = FMath::Clamp(FVector2D::DotProduct(Point - Start, Segment) / SegmentLengthSquared, 0.0, 1.0);
	return FVector2D::DistSquared(Point, Start + Segment * Alpha);
}

void AppendFlattenedBezier(
	const FVector2D& Start,
	const FVector2D& FirstControl,
	const FVector2D& SecondControl,
	const FVector2D& End,
	const int32 Depth,
	TArray<FVector2D>& OutPoints
)
{
	const double ToleranceSquared = FMath::Square(SplineFlatteningTolerance);
	const double FlatnessSquared =
		FMath::Max(PointLineDistanceSquared(FirstControl, Start, End), PointLineDistanceSquared(SecondControl, Start, End));
	if (FlatnessSquared <= ToleranceSquared || Depth >= MaximumSplineSubdivisionDepth)
	{
		OutPoints.Add(End);
		return;
	}

	const FVector2D StartFirst = (Start + FirstControl) * 0.5;
	const FVector2D FirstSecond = (FirstControl + SecondControl) * 0.5;
	const FVector2D SecondEnd = (SecondControl + End) * 0.5;
	const FVector2D LeftControl = (StartFirst + FirstSecond) * 0.5;
	const FVector2D RightControl = (FirstSecond + SecondEnd) * 0.5;
	const FVector2D Middle = (LeftControl + RightControl) * 0.5;
	AppendFlattenedBezier(Start, StartFirst, LeftControl, Middle, Depth + 1, OutPoints);
	AppendFlattenedBezier(Middle, RightControl, SecondEnd, End, Depth + 1, OutPoints);
}

struct FSplineTangentFactor
{
	float X = 0.0f;
	float Y = 0.0f;
};

struct FSplineTangentRule
{
	float HorizontalRange = 0.0f;
	float VerticalRange = 0.0f;
	FSplineTangentFactor FromHorizontal;
	FSplineTangentFactor FromVertical;
};

struct FSplineTangentRules
{
	FSplineTangentRule Forward;
	FSplineTangentRule Backward;
};

// WHY: the UGraphEditorSettings constructor values. Layout must be the same for every user, so a user's editor spline
// preferences are never read.
constexpr FSplineTangentRules UnrealDefaultSplineTangents{
	{ 1000.0f, 1000.0f, { 1.0f, 0.0f }, { 1.0f, 0.0f } },
	{ 200.0f,  200.0f,  { 2.0f, 0.0f }, { 1.5f, 0.0f } },
};

[[nodiscard]]
FVector2D SplineTangentOf(const FVector2D& Start, const FVector2D& End, const FSplineTangentRules& Rules)
{
	const float DeltaX = static_cast<float>(End.X) - static_cast<float>(Start.X);
	const float DeltaY = static_cast<float>(End.Y) - static_cast<float>(Start.Y);
	const FSplineTangentRule& Rule = DeltaX >= 0.0f ? Rules.Forward : Rules.Backward;
	const float ClampedX = FMath::Min(FMath::Abs(DeltaX), Rule.HorizontalRange);
	const float ClampedY = FMath::Min(FMath::Abs(DeltaY), Rule.VerticalRange);
	const FVector2f FromHorizontal = ClampedX * FVector2f(Rule.FromHorizontal.X, Rule.FromHorizontal.Y);
	const FVector2f FromVertical = ClampedY * FVector2f(Rule.FromVertical.X, Rule.FromVertical.Y);
	const FVector2f Tangent = FromHorizontal + FromVertical;
	return FVector2D(static_cast<double>(Tangent.X), static_cast<double>(Tangent.Y));
}

[[nodiscard]]
TArray<bool> ReversedKnotFlags(TConstArrayView<FVector2D> LogicalPoints, const FWireEndTangents Tangents)
{
	TArray<bool> bReversedKnots;
	bReversedKnots.Init(false, LogicalPoints.Num());
	bReversedKnots[0] = Tangents.Output == EKnotTangent::Reversed;
	bReversedKnots.Last() = Tangents.Input == EKnotTangent::Reversed;
	for (int32 Index = 1; Index + 1 < LogicalPoints.Num(); ++Index)
	{
		bReversedKnots[Index] = LogicalPoints[Index + 1].X < LogicalPoints[Index - 1].X;
	}
	return bReversedKnots;
}

[[nodiscard]]
TArray<FVector2D> FlattenRenderedPolyline(
	TConstArrayView<FVector2D> LogicalPoints, const FWireEndTangents Tangents, const FSplineTangentRules& Rules
)
{
	TArray<FVector2D> Result;
	if (LogicalPoints.IsEmpty()) { return Result; }
	const TArray<bool> bReversedKnots = ReversedKnotFlags(LogicalPoints, Tangents);
	Result.Add(LogicalPoints[0]);
	for (int32 Index = 1; Index < LogicalPoints.Num(); ++Index)
	{
		const FVector2D Start = LogicalPoints[Index - 1];
		const FVector2D End = LogicalPoints[Index];
		const FVector2D Tangent = SplineTangentOf(Start, End, Rules);
		const double StartTangentSign = bReversedKnots[Index - 1] ? -1.0 : 1.0;
		const double EndTangentSign = bReversedKnots[Index] ? -1.0 : 1.0;
		AppendFlattenedBezier(
			Start, Start + Tangent * (StartTangentSign / 3.0), End - Tangent * (EndTangentSign / 3.0), End, 0, Result
		);
	}
	return Result;
}

[[nodiscard]]
TArray<FVector2D> MakeCheckPolyline(
	TConstArrayView<FVector2D> LogicalPoints, const EWireCheckShape Shape, const FWireEndTangents Tangents
)
{
	return Shape == EWireCheckShape::Straight
			 ? TArray<FVector2D>(LogicalPoints.GetData(), LogicalPoints.Num())
			 : FlattenRenderedPolyline(LogicalPoints, Tangents, UnrealDefaultSplineTangents);
}

FBox2D Inflate(const FBox2D& Bounds, const double Amount)
{ return FBox2D(Bounds.Min - FVector2D(Amount), Bounds.Max + FVector2D(Amount)); }

bool SegmentIntersectsBox(const FVector2D& Start, const FVector2D& End, const FBox2D& Box)
{
	if (Box.IsInsideOrOn(Start) || Box.IsInsideOrOn(End)) { return true; }

	const FVector2D Delta = End - Start;
	double MinimumT = 0.0;
	double MaximumT = 1.0;

	const auto Clip =
		[&MinimumT, &MaximumT](const double Origin, const double Direction, const double Minimum, const double Maximum)
	{
		if (FMath::IsNearlyZero(Direction)) { return Origin >= Minimum && Origin <= Maximum; }

		double FirstT = (Minimum - Origin) / Direction;
		double SecondT = (Maximum - Origin) / Direction;
		if (FirstT > SecondT) { Swap(FirstT, SecondT); }
		MinimumT = FMath::Max(MinimumT, FirstT);
		MaximumT = FMath::Min(MaximumT, SecondT);
		return MinimumT <= MaximumT;
	};

	return Clip(Start.X, Delta.X, Box.Min.X, Box.Max.X) && Clip(Start.Y, Delta.Y, Box.Min.Y, Box.Max.Y);
}

bool SegmentsApart(const FVector2D& A0, const FVector2D& A1, const FVector2D& B0, const FVector2D& B1, const double Margin)
{
	return FMath::Min(A0.X, A1.X) - Margin > FMath::Max(B0.X, B1.X)
		|| FMath::Min(B0.X, B1.X) - Margin > FMath::Max(A0.X, A1.X)
		|| FMath::Min(A0.Y, A1.Y) - Margin > FMath::Max(B0.Y, B1.Y)
		|| FMath::Min(B0.Y, B1.Y) - Margin > FMath::Max(A0.Y, A1.Y);
}

bool SegmentApartFromBox(const FVector2D& A0, const FVector2D& A1, const FBox2D& Box, const double Margin)
{
	return Box.bIsValid
		&& (FMath::Min(A0.X, A1.X) - Margin > Box.Max.X || Box.Min.X - Margin > FMath::Max(A0.X, A1.X)
			|| FMath::Min(A0.Y, A1.Y) - Margin > Box.Max.Y || Box.Min.Y - Margin > FMath::Max(A0.Y, A1.Y));
}

constexpr double ApartMargin = 1.0;

FBox2D MakeKnotBounds(const FVector2D& Center)
{
	const FVector2D Extent(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	return FBox2D(Center - Extent, Center + Extent);
}

constexpr double ExactOverlapTolerance = 0.0;

bool BoxesOverlapWithPositiveArea(const FBox2D& First, const FBox2D& Second)
{ return First.bIsValid && Second.bIsValid && HasPositiveAreaIntersection(First, Second, ExactOverlapTolerance); }

bool BoxesWithinDistance(const FBox2D& First, const FBox2D& Second, const double Margin)
{
	if (!First.bIsValid || !Second.bIsValid) { return true; }
	return First.Min.X - Margin <= Second.Max.X && Second.Min.X - Margin <= First.Max.X
		&& First.Min.Y - Margin <= Second.Max.Y && Second.Min.Y - Margin <= First.Max.Y;
}

double Cross2D(const FVector2D& Left, const FVector2D& Right) { return CrossOf(FVector2D::ZeroVector, Left, Right); }

FSegmentInteraction GetSegmentInteraction(
	const FVector2D& FirstStart, const FVector2D& FirstEnd, const FVector2D& SecondStart, const FVector2D& SecondEnd
)
{
	FSegmentInteraction Result;
	const FVector2D FirstDelta = FirstEnd - FirstStart;
	const FVector2D SecondDelta = SecondEnd - SecondStart;
	const FVector2D BetweenStarts = SecondStart - FirstStart;
	const double Denominator = Cross2D(FirstDelta, SecondDelta);
	const double FirstLengthSquared = FirstDelta.SquaredLength();
	const double SecondLengthSquared = SecondDelta.SquaredLength();
	if (FirstLengthSquared <= UE_DOUBLE_SMALL_NUMBER)
	{
		if (SecondLengthSquared <= UE_DOUBLE_SMALL_NUMBER)
		{
			Result.bIntersects = FirstStart.Equals(SecondStart);
			Result.Intersection = FirstStart;
			return Result;
		}
		return GetSegmentInteraction(SecondStart, SecondEnd, FirstStart, FirstEnd);
	}

	if (FMath::IsNearlyZero(Denominator))
	{
		if (!FMath::IsNearlyZero(Cross2D(BetweenStarts, FirstDelta))) { return Result; }
		const double FirstT = FVector2D::DotProduct(BetweenStarts, FirstDelta) / FirstLengthSquared;
		const double SecondT = FirstT + FVector2D::DotProduct(SecondDelta, FirstDelta) / FirstLengthSquared;
		const double MinimumT = FMath::Max(0.0, FMath::Min(FirstT, SecondT));
		const double MaximumT = FMath::Min(1.0, FMath::Max(FirstT, SecondT));
		if (MaximumT < MinimumT - UE_DOUBLE_SMALL_NUMBER) { return Result; }
		Result.bIntersects = true;
		Result.Intersection = FirstStart + FirstDelta * MinimumT;
		Result.CollinearOverlap = FMath::Max(0.0, MaximumT - MinimumT) * FMath::Sqrt(FirstLengthSquared);
		Result.bCollinear = Result.CollinearOverlap > UE_DOUBLE_SMALL_NUMBER;
		return Result;
	}

	const double FirstT = Cross2D(BetweenStarts, SecondDelta) / Denominator;
	const double SecondT = Cross2D(BetweenStarts, FirstDelta) / Denominator;
	if (FirstT >= -UE_DOUBLE_SMALL_NUMBER && FirstT <= 1.0 + UE_DOUBLE_SMALL_NUMBER
		&& SecondT >= -UE_DOUBLE_SMALL_NUMBER && SecondT <= 1.0 + UE_DOUBLE_SMALL_NUMBER)
	{
		Result.bIntersects = true;
		Result.Intersection = FirstStart + FirstDelta * FirstT;
	}
	return Result;
}

bool IsTerminalAdjacentSegment(const FVector2D& Point, TConstArrayView<FVector2D> Polyline, const int32 SegmentEndIndex)
{
	return Polyline.Num() > 1
		&& ((SegmentEndIndex == 1 && Point.Equals(Polyline[0]))
			|| (SegmentEndIndex == Polyline.Num() - 1 && Point.Equals(Polyline.Last())));
}

double ProjectedOverlap(const double FirstStart, const double FirstEnd, const double SecondStart, const double SecondEnd)
{
	return FMath::Max(
		0.0,
		FMath::Min(FMath::Max(FirstStart, FirstEnd), FMath::Max(SecondStart, SecondEnd))
			- FMath::Max(FMath::Min(FirstStart, FirstEnd), FMath::Min(SecondStart, SecondEnd))
	);
}

double ParallelCrowdingCost(
	const FVector2D& FirstStart,
	const FVector2D& FirstEnd,
	const FVector2D& SecondStart,
	const FVector2D& SecondEnd,
	const double ChannelSpacing
)
{
	if (ChannelSpacing <= UE_DOUBLE_SMALL_NUMBER) { return 0.0; }
	const FVector2D FirstDelta = FirstEnd - FirstStart;
	const FVector2D SecondDelta = SecondEnd - SecondStart;
	const double FirstLength = FirstDelta.Length();
	const double SecondLength = SecondDelta.Length();
	if (FirstLength <= UE_DOUBLE_SMALL_NUMBER || SecondLength <= UE_DOUBLE_SMALL_NUMBER) { return 0.0; }

	const FVector2D Axis = FirstDelta / FirstLength;
	const double ParallelCosine = FMath::Abs(FVector2D::DotProduct(FirstDelta, SecondDelta) / (FirstLength * SecondLength));
	if (ParallelCosine < MinimumParallelCosine) { return 0.0; }

	const double FirstProjectionStart = FVector2D::DotProduct(FirstStart, Axis);
	const double FirstProjectionEnd = FVector2D::DotProduct(FirstEnd, Axis);
	const double SecondProjectionStart = FVector2D::DotProduct(SecondStart, Axis);
	const double SecondProjectionEnd = FVector2D::DotProduct(SecondEnd, Axis);
	const double Overlap =
		ProjectedOverlap(FirstProjectionStart, FirstProjectionEnd, SecondProjectionStart, SecondProjectionEnd);
	if (Overlap <= UE_DOUBLE_SMALL_NUMBER) { return 0.0; }

	const double SeparationSquared = FMath::Min(
		FMath::Min(
			PointLineDistanceSquared(FirstStart, SecondStart, SecondEnd),
			PointLineDistanceSquared(FirstEnd, SecondStart, SecondEnd)
		),
		FMath::Min(
			PointLineDistanceSquared(SecondStart, FirstStart, FirstEnd),
			PointLineDistanceSquared(SecondEnd, FirstStart, FirstEnd)
		)
	);
	const double Separation = FMath::Sqrt(FMath::Max(0.0, SeparationSquared));
	if (Separation >= ChannelSpacing) { return 0.0; }

	const double AlignmentWeight = (ParallelCosine - MinimumParallelCosine) / (1.0 - MinimumParallelCosine);
	return ParallelCrowdingPenalty * AlignmentWeight * (1.0 - Separation / ChannelSpacing) + Overlap;
}

double PolylineLength(TConstArrayView<FVector2D> Points)
{
	double Result = 0.0;
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		Result += FVector2D::Distance(Points[Index - 1], Points[Index]);
	}
	return Result;
}

[[nodiscard]]
FRouteGeometry MakeRouteGeometry(TConstArrayView<FVector2D> LogicalPoints, const EWireCheckShape Shape, const FWireEndTangents Tangents)
{
	FRouteGeometry Geometry;
	Geometry.RenderedPoints = MakeCheckPolyline(LogicalPoints, Shape, Tangents);
	Geometry.RenderedLength = PolylineLength(Geometry.RenderedPoints);
	Geometry.RenderedBounds = PolylineBounds(Geometry.RenderedPoints);
	Geometry.InteractionBounds = Geometry.RenderedBounds;
	for (int32 Index = 1; Index + 1 < LogicalPoints.Num(); ++Index)
	{
		Geometry.KnotBounds.Add(MakeKnotBounds(LogicalPoints[Index]));
		Geometry.InteractionBounds += Geometry.KnotBounds.Last();
	}
	return Geometry;
}

enum class ECostScan : uint8
{
	Continue,
	BudgetExhausted,
};

class FInteractionCostMeter
{
public:
	FInteractionCostMeter(
		const FRouteGeometry& InCandidate, const double InChannelSpacing, FRoutePlanningBudget& InBudget, const ESegmentPairs InSegmentPairs
	)
		: Candidate(InCandidate)
		, ChannelSpacing(InChannelSpacing)
		, Budget(InBudget)
		, SegmentPairs(InSegmentPairs)
	{
	}

	[[nodiscard]]
	double Measure(const TConstArrayView<FReservedRoute> ReservedRoutes)
	{
		for (const FReservedRoute& Reserved : ReservedRoutes)
		{
			if (!BoxesWithinDistance(Candidate.InteractionBounds, Reserved.InteractionBounds, ChannelSpacing + 1.0))
			{
				continue;
			}
			if (ScanReserved(Reserved) == ECostScan::BudgetExhausted) { break; }
		}
		return Cost;
	}

private:
	[[nodiscard]]
	ECostScan ScanReserved(const FReservedRoute& Reserved)
	{
		if (ScanCandidateKnots(Reserved) == ECostScan::BudgetExhausted) { return ECostScan::BudgetExhausted; }
		if (ScanReservedKnots(Reserved) == ECostScan::BudgetExhausted) { return ECostScan::BudgetExhausted; }
		if (SegmentPairs == ESegmentPairs::Skip) { return ECostScan::Continue; }
		return ScanSegmentPairs(Reserved);
	}

	[[nodiscard]]
	FBox2D SpacedKnot(const FBox2D& Knot) const
	{ return Inflate(Knot, ChannelSpacing * 0.5); }

	[[nodiscard]]
	ECostScan ScanCandidateKnots(const FReservedRoute& Reserved)
	{
		for (const FBox2D& CandidateKnot : Candidate.KnotBounds)
		{
			const FBox2D SpacedCandidate = SpacedKnot(CandidateKnot);
			if (ScanKnotPairs(SpacedCandidate, Reserved.KnotBounds) == ECostScan::BudgetExhausted)
			{
				return ECostScan::BudgetExhausted;
			}
			if (ScanBoxAgainstSegments(SpacedCandidate, Reserved.Points) == ECostScan::BudgetExhausted)
			{
				return ECostScan::BudgetExhausted;
			}
		}
		return ECostScan::Continue;
	}

	[[nodiscard]]
	ECostScan ScanKnotPairs(const FBox2D& SpacedCandidate, const TConstArrayView<FBox2D> ReservedKnots)
	{
		for (const FBox2D& ReservedKnot : ReservedKnots)
		{
			if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return ECostScan::BudgetExhausted; }
			if (SpacedCandidate.Intersect(SpacedKnot(ReservedKnot))) { Cost += KnotCollisionPenalty; }
		}
		return ECostScan::Continue;
	}

	[[nodiscard]]
	ECostScan ScanReservedKnots(const FReservedRoute& Reserved)
	{
		for (const FBox2D& ReservedKnot : Reserved.KnotBounds)
		{
			if (ScanBoxAgainstSegments(SpacedKnot(ReservedKnot), Candidate.RenderedPoints) == ECostScan::BudgetExhausted)
			{
				return ECostScan::BudgetExhausted;
			}
		}
		return ECostScan::Continue;
	}

	[[nodiscard]]
	ECostScan ScanBoxAgainstSegments(const FBox2D& Box, const TConstArrayView<FVector2D> Points)
	{
		for (int32 SegmentIndex = 1; SegmentIndex < Points.Num(); ++SegmentIndex)
		{
			const FVector2D& Start = Points[SegmentIndex - 1];
			const FVector2D& End = Points[SegmentIndex];
			if (Budget.bSkipFarPairs && SegmentApartFromBox(Start, End, Box, ApartMargin)) { continue; }
			if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return ECostScan::BudgetExhausted; }
			if (SegmentIntersectsBox(Start, End, Box)) { Cost += KnotSegmentPenalty; }
		}
		return ECostScan::Continue;
	}

	[[nodiscard]]
	ECostScan ScanSegmentPairs(const FReservedRoute& Reserved)
	{
		const double CrowdingMargin = ChannelSpacing + ApartMargin;
		const TConstArrayView<FVector2D> Points = Candidate.RenderedPoints;
		for (int32 CandidateSegment = 1; CandidateSegment < Points.Num(); ++CandidateSegment)
		{
			const bool bFarFromReserved =
				Budget.bSkipFarPairs
				&& SegmentApartFromBox(Points[CandidateSegment - 1], Points[CandidateSegment], Reserved.Bounds, CrowdingMargin);
			if (bFarFromReserved) { continue; }
			if (ScanReservedSegments(Reserved, CandidateSegment, CrowdingMargin) == ECostScan::BudgetExhausted)
			{
				return ECostScan::BudgetExhausted;
			}
		}
		return ECostScan::Continue;
	}

	[[nodiscard]]
	ECostScan ScanReservedSegments(const FReservedRoute& Reserved, const int32 CandidateSegment, const double CrowdingMargin)
	{
		const FVector2D CandidateStart = Candidate.RenderedPoints[CandidateSegment - 1];
		const FVector2D CandidateEnd = Candidate.RenderedPoints[CandidateSegment];
		for (int32 ReservedSegment = 1; ReservedSegment < Reserved.Points.Num(); ++ReservedSegment)
		{
			const FVector2D ReservedStart = Reserved.Points[ReservedSegment - 1];
			const FVector2D ReservedEnd = Reserved.Points[ReservedSegment];
			if (Budget.bSkipFarPairs
				&& SegmentsApart(CandidateStart, CandidateEnd, ReservedStart, ReservedEnd, CrowdingMargin))
			{
				continue;
			}
			if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return ECostScan::BudgetExhausted; }
			Cost += SegmentPairCost(Reserved, CandidateSegment, ReservedSegment);
		}
		return ECostScan::Continue;
	}

	[[nodiscard]]
	double SegmentPairCost(const FReservedRoute& Reserved, const int32 CandidateSegment, const int32 ReservedSegment) const
	{
		const FVector2D CandidateStart = Candidate.RenderedPoints[CandidateSegment - 1];
		const FVector2D CandidateEnd = Candidate.RenderedPoints[CandidateSegment];
		const FVector2D ReservedStart = Reserved.Points[ReservedSegment - 1];
		const FVector2D ReservedEnd = Reserved.Points[ReservedSegment];
		const FSegmentInteraction Interaction =
			GetSegmentInteraction(CandidateStart, CandidateEnd, ReservedStart, ReservedEnd);
		if (Interaction.bCollinear) { return SegmentOverlapPenalty + Interaction.CollinearOverlap; }
		if (Interaction.bIntersects
			&& !MeetAtSharedTerminal(Interaction.Intersection, Reserved, CandidateSegment, ReservedSegment))
		{
			return CrossingPenalty;
		}
		return ParallelCrowdingCost(CandidateStart, CandidateEnd, ReservedStart, ReservedEnd, ChannelSpacing);
	}

	[[nodiscard]]
	bool MeetAtSharedTerminal(
		const FVector2D& Intersection, const FReservedRoute& Reserved, const int32 CandidateSegment, const int32 ReservedSegment
	) const
	{
		return IsTerminalAdjacentSegment(Intersection, Candidate.RenderedPoints, CandidateSegment)
			&& IsTerminalAdjacentSegment(Intersection, Reserved.Points, ReservedSegment);
	}

	const FRouteGeometry& Candidate;
	double ChannelSpacing = 0.0;
	FRoutePlanningBudget& Budget;
	ESegmentPairs SegmentPairs = ESegmentPairs::Check;
	double Cost = 0.0;
};

double RouteInteractionCost(
	const FRouteGeometry& Candidate,
	TConstArrayView<FReservedRoute> ReservedRoutes,
	const double ChannelSpacing,
	FRoutePlanningBudget& Budget,
	const ESegmentPairs SegmentPairs = ESegmentPairs::Check
)
{
	FInteractionCostMeter Meter(Candidate, ChannelSpacing, Budget, SegmentPairs);
	return Meter.Measure(ReservedRoutes);
}

struct FAxisRun
{
	double Fixed = 0.0;
	double Min = 0.0;
	double Max = 0.0;
	const UEdGraphPin* OutputPin = nullptr;
};

struct FLaneRuns
{
	TArray<FAxisRun> Horizontal;
	TArray<FAxisRun> Vertical;
};

enum class ERunAxis : uint8
{
	Horizontal,
	Vertical,
	Neither,
};

[[nodiscard]]
ERunAxis AxisOf(const FVector2D& Start, const FVector2D& End)
{
	if (FMath::Abs(End.Y - Start.Y) <= 0.5 && FMath::Abs(End.X - Start.X) > 1.0) { return ERunAxis::Horizontal; }
	if (FMath::Abs(End.X - Start.X) <= 0.5 && FMath::Abs(End.Y - Start.Y) > 1.0) { return ERunAxis::Vertical; }
	return ERunAxis::Neither;
}

[[nodiscard]]
FAxisRun RunOf(const FVector2D& Start, const FVector2D& End, const ERunAxis Axis, const UEdGraphPin* OutputPin)
{
	const bool bHorizontal = Axis == ERunAxis::Horizontal;
	return FAxisRun{
		bHorizontal ? Start.Y : Start.X,
		bHorizontal ? FMath::Min(Start.X, End.X) : FMath::Min(Start.Y, End.Y),
		bHorizontal ? FMath::Max(Start.X, End.X) : FMath::Max(Start.Y, End.Y),
		OutputPin,
	};
}

[[nodiscard]]
bool CanExtendRun(const FAxisRun& Last, const FAxisRun& Next)
{
	return Last.OutputPin == Next.OutputPin && FMath::IsNearlyEqual(Last.Fixed, Next.Fixed, 0.5)
		&& Next.Min <= Last.Max + 0.5 && Next.Max >= Last.Min - 0.5;
}

void AddOrExtendRun(TArray<FAxisRun>& List, const FAxisRun& Run)
{
	if (List.IsEmpty() || !CanExtendRun(List.Last(), Run))
	{
		List.Add(Run);
		return;
	}
	List.Last().Min = FMath::Min(List.Last().Min, Run.Min);
	List.Last().Max = FMath::Max(List.Last().Max, Run.Max);
}

[[nodiscard]]
FLaneRuns CollectLaneRuns(TConstArrayView<FReservedRoute> ReservedRoutes)
{
	FLaneRuns Runs;
	for (const FReservedRoute& Reserved : ReservedRoutes)
	{
		for (int32 Index = 1; Index < Reserved.Points.Num(); ++Index)
		{
			const FVector2D& Start = Reserved.Points[Index - 1];
			const FVector2D& End = Reserved.Points[Index];
			const ERunAxis Axis = AxisOf(Start, End);
			if (Axis == ERunAxis::Neither) { continue; }
			AddOrExtendRun(
				Axis == ERunAxis::Horizontal ? Runs.Horizontal : Runs.Vertical, RunOf(Start, End, Axis, Reserved.OutputPin)
			);
		}
	}
	return Runs;
}

[[nodiscard]]
bool LaneSpanIsFree(
	const FLaneRuns& Runs, const double Y, const double FromX, const double ToX, const double Channel, const UEdGraphPin* OutputPin
)
{
	const double Low = FMath::Min(FromX, ToX);
	const double High = FMath::Max(FromX, ToX);
	for (const FAxisRun& Run : Runs.Horizontal)
	{
		if (Run.OutputPin == OutputPin) { continue; }
		if (FMath::Abs(Run.Fixed - Y) < Channel - 0.5 && Run.Max > Low - 0.5 && Run.Min < High + 0.5) { return false; }
	}
	return true;
}

[[nodiscard]]
double FirstFreeLane(
	const FLaneRuns& Runs,
	const double Y,
	const double FromX,
	const double ToX,
	const double Channel,
	const double Direction,
	const UEdGraphPin* OutputPin
)
{
	constexpr int32 MaxLaneSteps = 8;
	for (int32 Step = 0; Step <= MaxLaneSteps; ++Step)
	{
		const double Lane = Y + Direction * Step * Channel;
		if (LaneSpanIsFree(Runs, Lane, FromX, ToX, Channel, OutputPin)) { return Lane; }
	}
	return Y;
}

[[nodiscard]]
double LaneRunCost(TConstArrayView<FVector2D> Logical, const FLaneRuns& Runs, const double Channel, const UEdGraphPin* OutputPin)
{
	double Cost = 0.0;
	for (int32 Index = 1; Index < Logical.Num(); ++Index)
	{
		const FVector2D& Start = Logical[Index - 1];
		const FVector2D& End = Logical[Index];
		const bool bHorizontal = FMath::IsNearlyEqual(Start.Y, End.Y, 0.5);
		if (!bHorizontal && !FMath::IsNearlyEqual(Start.X, End.X, 0.5)) { continue; }
		const double Fixed = bHorizontal ? Start.Y : Start.X;
		const double Low = bHorizontal ? FMath::Min(Start.X, End.X) : FMath::Min(Start.Y, End.Y);
		const double High = bHorizontal ? FMath::Max(Start.X, End.X) : FMath::Max(Start.Y, End.Y);
		for (const FAxisRun& Run : bHorizontal ? Runs.Horizontal : Runs.Vertical)
		{
			if (Run.OutputPin == OutputPin) { continue; }
			const double Overlap = FMath::Min(High, Run.Max) - FMath::Max(Low, Run.Min);
			if (Overlap <= UE_DOUBLE_SMALL_NUMBER) { continue; }
			const double Separation = FMath::Abs(Run.Fixed - Fixed);
			if (Separation < 0.5) { Cost += SegmentOverlapPenalty + Overlap; }
			else if (Separation < Channel) { Cost += ParallelCrowdingPenalty * (1.0 - Separation / Channel) + Overlap; }
		}
	}
	return Cost;
}

[[nodiscard]]
bool SegmentEntersBoxInside(const FVector2D& Start, const FVector2D& End, const FBox2D& Box)
{
	constexpr double ScorecardInset = 1.0;
	const FBox2D Inside(Box.Min + FVector2D(ScorecardInset), Box.Max - FVector2D(ScorecardInset));
	if (Inside.Min.X >= Inside.Max.X || Inside.Min.Y >= Inside.Max.Y) { return false; }
	return SegmentIntersectsBox(Start, End, Inside);
}

[[nodiscard]]
bool RenderedPolylineEntersBoxes(const FRouteGeometry& Geometry, TConstArrayView<FBox2D> Boxes)
{
	for (const FBox2D& Box : Boxes)
	{
		if (!Box.bIsValid || !BoxesWithinDistance(Geometry.RenderedBounds, Box, 0.0)) { continue; }
		for (int32 Index = 1; Index < Geometry.RenderedPoints.Num(); ++Index)
		{
			if (SegmentEntersBoxInside(Geometry.RenderedPoints[Index - 1], Geometry.RenderedPoints[Index], Box))
			{
				return true;
			}
		}
	}
	return false;
}

[[nodiscard]]
FReservedRoute MakeReservation(const FRerouteEdge& Edge, TConstArrayView<FVector2D> Waypoints, const EWireCheckShape Shape)
{
	FReservedRoute Reservation;
	Reservation.StableKey = Edge.StableKey;
	Reservation.OutputPin = Edge.OutputPin;
	Reservation.InputPin = Edge.InputPin;
	Reservation.bExecution = Edge.bExecution;
	Reservation.bExistingGeneratedRoute = Edge.bExistingGeneratedRoute;
	TArray<FVector2D> LogicalPoints;
	LogicalPoints.Reserve(Waypoints.Num() + 2);
	LogicalPoints.Add(Edge.OutputAnchor);
	for (const FVector2D& Waypoint : Waypoints)
	{
		LogicalPoints.Add(Waypoint);
	}
	LogicalPoints.Add(Edge.InputAnchor);
	FRouteGeometry Geometry = MakeRouteGeometry(LogicalPoints, Shape, Edge.Tangents);
	Reservation.Points = MoveTemp(Geometry.RenderedPoints);
	Reservation.KnotBounds = MoveTemp(Geometry.KnotBounds);
	Reservation.Bounds = Geometry.RenderedBounds;
	Reservation.InteractionBounds = Geometry.InteractionBounds;
	return Reservation;
}

enum class EOverlapScan : uint8
{
	Clear,
	Hit,
	BudgetExhausted,
};

[[nodiscard]]
FBox2D BoundsOfBoxes(const TConstArrayView<FBox2D> Boxes)
{
	FBox2D Union(EForceInit::ForceInit);
	for (const FBox2D& Box : Boxes)
	{
		Union += Box;
	}
	return Union;
}

[[nodiscard]]
FString DescribeKnotHit(const TCHAR* Kind, const FString& Name, const FBox2D& Knot)
{ return FString::Printf(TEXT("%s %s at (%.0f,%.0f)"), Kind, *Name, Knot.GetCenter().X, Knot.GetCenter().Y); }

[[nodiscard]]
EOverlapScan ScanOwnKnots(const TConstArrayView<FBox2D> Knots, FRoutePlanningBudget& Budget, FString* OutHit)
{
	for (int32 FirstIndex = 0; FirstIndex < Knots.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Knots.Num(); ++SecondIndex)
		{
			if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return EOverlapScan::BudgetExhausted; }
			if (!BoxesOverlapWithPositiveArea(Knots[FirstIndex], Knots[SecondIndex])) { continue; }
			if (OutHit != nullptr) { *OutHit = TEXT("own knots"); }
			return EOverlapScan::Hit;
		}
	}
	return EOverlapScan::Clear;
}

[[nodiscard]]
EOverlapScan ScanKnotsAgainstObstacle(
	const TConstArrayView<FBox2D> Knots, const FRerouteObstacle& Obstacle, FRoutePlanningBudget& Budget, FString* OutHit
)
{
	for (const FBox2D& Knot : Knots)
	{
		if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return EOverlapScan::BudgetExhausted; }
		if (!BoxesOverlapWithPositiveArea(Knot, Obstacle.Bounds)) { continue; }
		if (OutHit != nullptr)
		{
			*OutHit = DescribeKnotHit(
				TEXT("node"), Obstacle.Node != nullptr ? Obstacle.Node->GetName() : FString(TEXT("?")), Knot
			);
		}
		return EOverlapScan::Hit;
	}
	return EOverlapScan::Clear;
}

[[nodiscard]]
EOverlapScan ScanKnotsAgainstReservedRoute(
	const TConstArrayView<FBox2D> Knots, const FReservedRoute& Reserved, FRoutePlanningBudget& Budget, FString* OutHit
)
{
	for (const FBox2D& Knot : Knots)
	{
		for (const FBox2D& ReservedKnot : Reserved.KnotBounds)
		{
			if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return EOverlapScan::BudgetExhausted; }
			if (!BoxesOverlapWithPositiveArea(Knot, ReservedKnot)) { continue; }
			if (OutHit != nullptr) { *OutHit = DescribeKnotHit(TEXT("route"), Reserved.StableKey.Right(40), Knot); }
			return EOverlapScan::Hit;
		}
	}
	return EOverlapScan::Clear;
}

[[nodiscard]]
EOverlapScan ScanKnotsAgainstObstacles(
	const TConstArrayView<FBox2D> Knots,
	const FBox2D& KnotUnion,
	const TConstArrayView<FRerouteObstacle> Obstacles,
	FRoutePlanningBudget& Budget,
	FString* OutHit
)
{
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (!BoxesWithinDistance(KnotUnion, Obstacle.Bounds, 0.0)) { continue; }
		const EOverlapScan Scan = ScanKnotsAgainstObstacle(Knots, Obstacle, Budget, OutHit);
		if (Scan != EOverlapScan::Clear) { return Scan; }
	}
	return EOverlapScan::Clear;
}

[[nodiscard]]
EOverlapScan ScanKnotsAgainstReservedRoutes(
	const TConstArrayView<FBox2D> Knots,
	const FBox2D& KnotUnion,
	const TConstArrayView<FReservedRoute> ReservedRoutes,
	FRoutePlanningBudget& Budget,
	FString* OutHit
)
{
	for (const FReservedRoute& Reserved : ReservedRoutes)
	{
		if (Reserved.KnotBounds.IsEmpty() || !BoxesWithinDistance(KnotUnion, Reserved.InteractionBounds, 0.0))
		{
			continue;
		}
		const EOverlapScan Scan = ScanKnotsAgainstReservedRoute(Knots, Reserved, Budget, OutHit);
		if (Scan != EOverlapScan::Clear) { return Scan; }
	}
	return EOverlapScan::Clear;
}

[[nodiscard]]
EOverlapScan ScanKnotCollisions(
	const TConstArrayView<FBox2D> Knots,
	const TConstArrayView<FRerouteObstacle> Obstacles,
	const TConstArrayView<FReservedRoute> ReservedRoutes,
	FRoutePlanningBudget& Budget,
	FString* OutHit
)
{
	const EOverlapScan Own = ScanOwnKnots(Knots, Budget, OutHit);
	if (Own != EOverlapScan::Clear || Knots.IsEmpty()) { return Own; }
	const FBox2D KnotUnion = BoundsOfBoxes(Knots);
	const EOverlapScan Nodes = ScanKnotsAgainstObstacles(Knots, KnotUnion, Obstacles, Budget, OutHit);
	if (Nodes != EOverlapScan::Clear) { return Nodes; }
	return ScanKnotsAgainstReservedRoutes(Knots, KnotUnion, ReservedRoutes, Budget, OutHit);
}

[[nodiscard]]
bool CandidateKnotBoundsCollide(
	const FRouteGeometry& Candidate,
	const TConstArrayView<FRerouteObstacle> Obstacles,
	const TConstArrayView<FReservedRoute> ReservedRoutes,
	FRoutePlanningBudget& Budget,
	FString* OutHit = nullptr
)
{ return ScanKnotCollisions(Candidate.KnotBounds, Obstacles, ReservedRoutes, Budget, OutHit) == EOverlapScan::Hit; }

struct FRouteWireEnds
{
	const UEdGraphNode* OutputNode = nullptr;
	const UEdGraphNode* InputNode = nullptr;
	FWireEndTangents Tangents;
	TConstArrayView<FVector2D> LogicalPoints;
};

[[nodiscard]]
FBox2D TrimObstacleAtWireEnds(const FRerouteObstacle& Obstacle, const FRouteWireEnds& Ends, const double Inflation)
{
	FBox2D Bounds = Inflate(Obstacle.Bounds, Inflation);
	if (Obstacle.Node == Ends.OutputNode)
	{
		const double OutputX = Ends.LogicalPoints[0].X;
		if (Ends.Tangents.Output == EKnotTangent::Reversed)
		{
			Bounds.Min.X = FMath::Max(Bounds.Min.X, OutputX + SplineFlatteningTolerance);
		}
		else
		{
			Bounds.Max.X = FMath::Min(Bounds.Max.X, OutputX - SplineFlatteningTolerance);
		}
	}
	else if (Obstacle.Node == Ends.InputNode)
	{
		const double InputX = Ends.LogicalPoints.Last().X;
		if (Ends.Tangents.Input == EKnotTangent::Reversed)
		{
			Bounds.Max.X = FMath::Min(Bounds.Max.X, InputX - SplineFlatteningTolerance);
		}
		else
		{
			Bounds.Min.X = FMath::Max(Bounds.Min.X, InputX + SplineFlatteningTolerance);
		}
	}
	return Bounds;
}

[[nodiscard]]
EOverlapScan ScanPolylineAgainstObstacle(
	const FRouteGeometry& Geometry,
	const FRerouteObstacle& Obstacle,
	const FRouteWireEnds& Ends,
	const double Inflation,
	FRoutePlanningBudget& Budget
)
{
	for (int32 PointIndex = 1; PointIndex < Geometry.RenderedPoints.Num(); ++PointIndex)
	{
		const FVector2D& Start = Geometry.RenderedPoints[PointIndex - 1];
		const FVector2D& End = Geometry.RenderedPoints[PointIndex];
		if (Budget.bSkipFarPairs && SegmentApartFromBox(Start, End, Inflate(Obstacle.Bounds, Inflation), ApartMargin))
		{
			continue;
		}
		if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return EOverlapScan::BudgetExhausted; }
		const FBox2D EffectiveBounds = TrimObstacleAtWireEnds(Obstacle, Ends, Inflation);
		if (EffectiveBounds.Min.X > EffectiveBounds.Max.X) { continue; }
		if (SegmentIntersectsBox(Start, End, EffectiveBounds)) { return EOverlapScan::Hit; }
	}
	return EOverlapScan::Clear;
}

[[nodiscard]]
bool RenderedPolylineIntersectsAnyObstacle(
	const FRouteGeometry& Geometry,
	const TConstArrayView<FRerouteObstacle> Obstacles,
	const FRouteWireEnds& Ends,
	const double Clearance,
	FRoutePlanningBudget& Budget,
	const UEdGraphNode** OutHitNode = nullptr
)
{
	const double Inflation = Clearance + SplineFlatteningTolerance;
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (!Obstacle.Bounds.bIsValid || !BoxesWithinDistance(Geometry.RenderedBounds, Obstacle.Bounds, Inflation))
		{
			continue;
		}
		const EOverlapScan Scan = ScanPolylineAgainstObstacle(Geometry, Obstacle, Ends, Inflation, Budget);
		if (Scan == EOverlapScan::BudgetExhausted) { return false; }
		if (Scan == EOverlapScan::Clear) { continue; }
		if (OutHitNode != nullptr) { *OutHitNode = Obstacle.Node; }
		return true;
	}
	return false;
}

[[nodiscard]]
bool RenderedPolylineEntersNodeInterior(
	const FRouteGeometry& Geometry,
	TConstArrayView<FRerouteObstacle> Obstacles,
	const UEdGraphNode* OutputNode,
	const UEdGraphNode* InputNode,
	FRoutePlanningBudget& Budget
)
{
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (!Obstacle.Bounds.bIsValid || Obstacle.Node == OutputNode || Obstacle.Node == InputNode) { continue; }
		if (Obstacle.Node != nullptr && Obstacle.Node->IsA<UK2Node_Knot>()) { continue; }
		if (!BoxesWithinDistance(Geometry.RenderedBounds, Obstacle.Bounds, 0.0)) { continue; }
		for (int32 PointIndex = 1; PointIndex < Geometry.RenderedPoints.Num(); ++PointIndex)
		{
			if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return false; }
			if (SegmentEntersBoxInside(
					Geometry.RenderedPoints[PointIndex - 1], Geometry.RenderedPoints[PointIndex], Obstacle.Bounds
				))
			{
				return true;
			}
		}
	}
	return false;
}

[[nodiscard]]
bool IsBackwardRerouteEdge(const FRerouteEdge& Edge, const FRerouteSettings& Settings, const double GridSize)
{ return Edge.InputAnchor.X <= Edge.OutputAnchor.X + FMath::Max(Settings.ChannelSpacing, GridSize); }

TArray<FVector2D> SimplifyPolyline(TArray<FVector2D> Points)
{
	for (int32 Index = Points.Num() - 2; Index > 0; --Index)
	{
		const FVector2D Previous = Points[Index - 1];
		const FVector2D Current = Points[Index];
		const FVector2D Next = Points[Index + 1];
		const bool bSameX = FMath::IsNearlyEqual(Previous.X, Current.X) && FMath::IsNearlyEqual(Current.X, Next.X);
		const bool bSameY = FMath::IsNearlyEqual(Previous.Y, Current.Y) && FMath::IsNearlyEqual(Current.Y, Next.Y);
		if (bSameX || bSameY || Current.Equals(Previous) || Current.Equals(Next)) { Points.RemoveAt(Index); }
	}
	return Points;
}

TArray<FVector2D> RemoveRepeatedPoints(TArray<FVector2D> Points)
{
	for (int32 Index = Points.Num() - 1; Index > 0; --Index)
	{
		if (Points[Index].Equals(Points[Index - 1])) { Points.RemoveAt(Index); }
	}
	return Points;
}

bool IsOrthogonalPolyline(TConstArrayView<FVector2D> Points)
{
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		if (!FMath::IsNearlyEqual(Points[Index - 1].X, Points[Index].X)
			&& !FMath::IsNearlyEqual(Points[Index - 1].Y, Points[Index].Y))
		{
			return false;
		}
	}
	return true;
}

bool RenderedPolylineSelfIntersects(const FRouteGeometry& Geometry, FRoutePlanningBudget& Budget)
{
	for (int32 FirstSegment = 1; FirstSegment < Geometry.RenderedPoints.Num(); ++FirstSegment)
	{
		for (int32 SecondSegment = FirstSegment + 2; SecondSegment < Geometry.RenderedPoints.Num(); ++SecondSegment)
		{
			if (Budget.bSkipFarPairs
				&& SegmentsApart(
					Geometry.RenderedPoints[FirstSegment - 1],
					Geometry.RenderedPoints[FirstSegment],
					Geometry.RenderedPoints[SecondSegment - 1],
					Geometry.RenderedPoints[SecondSegment],
					ApartMargin
				))
			{
				continue;
			}
			if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return false; }
			const FSegmentInteraction Interaction = GetSegmentInteraction(
				Geometry.RenderedPoints[FirstSegment - 1],
				Geometry.RenderedPoints[FirstSegment],
				Geometry.RenderedPoints[SecondSegment - 1],
				Geometry.RenderedPoints[SecondSegment]
			);
			if (Interaction.bIntersects) { return true; }
		}
	}
	return false;
}

bool PinsSharePhysicalTerminal(const UEdGraphPin* First, const UEdGraphPin* Second)
{
	if (First == nullptr || Second == nullptr) { return false; }
	if (First == Second) { return true; }
	UEdGraphNode* FirstNode = First->GetOwningNodeUnchecked();
	return FirstNode != nullptr && FirstNode == Second->GetOwningNodeUnchecked() && FirstNode->IsA<UK2Node_Knot>();
}

struct FRouteEndHits
{
	bool bAtOutput = false;
	bool bAtInput = false;
};

[[nodiscard]]
FRouteEndHits EndHitsAt(const FVector2D& Intersection, const TConstArrayView<FVector2D> Points, const int32 Segment)
{
	return FRouteEndHits{
		Segment == 1 && Intersection.Equals(Points[0]),
		Segment == Points.Num() - 1 && Intersection.Equals(Points.Last()),
	};
}

[[nodiscard]]
bool ShareTerminal(const UEdGraphPin* CurrentPin, const FRouteEndHits& ReservedHits, const FReservedRoute& Reserved)
{
	return (ReservedHits.bAtOutput && PinsSharePhysicalTerminal(CurrentPin, Reserved.OutputPin))
		|| (ReservedHits.bAtInput && PinsSharePhysicalTerminal(CurrentPin, Reserved.InputPin));
}

[[nodiscard]]
bool RouteBoundsMayMeet(const FRouteGeometry& Route, const FReservedRoute& Reserved)
{
	const FBox2D& RouteBounds = Route.RenderedBounds;
	const FBox2D& ReservedBounds = Reserved.Bounds;
	return RouteBounds.bIsValid && ReservedBounds.bIsValid
		&& !(RouteBounds.Max.X < ReservedBounds.Min.X || ReservedBounds.Max.X < RouteBounds.Min.X
			 || RouteBounds.Max.Y < ReservedBounds.Min.Y || ReservedBounds.Max.Y < RouteBounds.Min.Y);
}

enum class EIntersectionScan : uint8
{
	StopAtFirst,
	CountAll,
};

class FRouteCrossingScan
{
public:
	FRouteCrossingScan(
		const FRouteGeometry& InRoute, const FRerouteEdge& InEdge, const FReservedRoute& InReserved, FRoutePlanningBudget& InBudget
	)
		: Route(InRoute)
		, Edge(InEdge)
		, Reserved(InReserved)
		, Budget(InBudget)
	{
	}

	[[nodiscard]]
	int32 Count(const EIntersectionScan Mode)
	{
		if (!RouteBoundsMayMeet(Route, Reserved)) { return 0; }
		int32 Found = 0;
		for (int32 RouteSegment = 1; RouteSegment < Route.RenderedPoints.Num(); ++RouteSegment)
		{
			if (IsFarFromReservedBounds(RouteSegment)) { continue; }
			for (int32 ReservedSegment = 1; ReservedSegment < Reserved.Points.Num(); ++ReservedSegment)
			{
				if (IsFarPair(RouteSegment, ReservedSegment)) { continue; }
				if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return Found; }
				if (!IsBlockingCrossing(RouteSegment, ReservedSegment)) { continue; }
				++Found;
				if (Mode == EIntersectionScan::StopAtFirst) { return Found; }
			}
		}
		return Found;
	}

private:
	[[nodiscard]]
	bool IsFarFromReservedBounds(const int32 RouteSegment) const
	{
		return Budget.bSkipFarPairs
			&& SegmentApartFromBox(
				   Route.RenderedPoints[RouteSegment - 1], Route.RenderedPoints[RouteSegment], Reserved.Bounds, ApartMargin
			);
	}

	[[nodiscard]]
	bool IsFarPair(const int32 RouteSegment, const int32 ReservedSegment) const
	{
		return Budget.bSkipFarPairs
			&& SegmentsApart(
				   Route.RenderedPoints[RouteSegment - 1],
				   Route.RenderedPoints[RouteSegment],
				   Reserved.Points[ReservedSegment - 1],
				   Reserved.Points[ReservedSegment],
				   ApartMargin
			);
	}

	[[nodiscard]]
	bool IsBlockingCrossing(const int32 RouteSegment, const int32 ReservedSegment) const
	{
		const FSegmentInteraction Interaction = GetSegmentInteraction(
			Route.RenderedPoints[RouteSegment - 1],
			Route.RenderedPoints[RouteSegment],
			Reserved.Points[ReservedSegment - 1],
			Reserved.Points[ReservedSegment]
		);
		return Interaction.bIntersects
			&& (Interaction.bCollinear || !IsExactSharedTerminal(Interaction.Intersection, RouteSegment, ReservedSegment));
	}

	[[nodiscard]]
	bool IsExactSharedTerminal(const FVector2D& Intersection, const int32 RouteSegment, const int32 ReservedSegment) const
	{
		if (Route.RenderedPoints.IsEmpty() || Reserved.Points.IsEmpty()) { return false; }
		const FRouteEndHits CurrentHits = EndHitsAt(Intersection, Route.RenderedPoints, RouteSegment);
		const FRouteEndHits ReservedHits = EndHitsAt(Intersection, Reserved.Points, ReservedSegment);
		return (CurrentHits.bAtOutput && ShareTerminal(Edge.OutputPin, ReservedHits, Reserved))
			|| (CurrentHits.bAtInput && ShareTerminal(Edge.InputPin, ReservedHits, Reserved));
	}

	const FRouteGeometry& Route;
	const FRerouteEdge& Edge;
	const FReservedRoute& Reserved;
	FRoutePlanningBudget& Budget;
};

bool RouteIntersectsReservedRoute(
	const FRouteGeometry& Route, const FRerouteEdge& Edge, const FReservedRoute& Reserved, FRoutePlanningBudget& Budget
)
{ return FRouteCrossingScan(Route, Edge, Reserved, Budget).Count(EIntersectionScan::StopAtFirst) > 0; }

int32 CountRouteIntersections(
	const FRouteGeometry& Route, const FRerouteEdge& Edge, const FReservedRoute& Reserved, FRoutePlanningBudget& Budget
)
{ return FRouteCrossingScan(Route, Edge, Reserved, Budget).Count(EIntersectionScan::CountAll); }

TMap<FString, int32> CollectRouteIntersectionCounts(
	const FRouteGeometry& Route,
	const FRerouteEdge& Edge,
	TConstArrayView<FReservedRoute> ReservedRoutes,
	FRoutePlanningBudget& Budget
)
{
	TMap<FString, int32> Result;
	for (const FReservedRoute& Reserved : ReservedRoutes)
	{
		const int32 IntersectionCount = CountRouteIntersections(Route, Edge, Reserved, Budget);
		if (IntersectionCount > 0) { Result.FindOrAdd(Reserved.StableKey) += IntersectionCount; }
		if (Budget.bExhausted) { break; }
	}
	return Result;
}

bool KnotHasAdditionalConnections(const UEdGraphNode* Node)
{
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr) { return false; }
	const UEdGraphPin* InputPin = Knot->GetInputPin();
	const UEdGraphPin* OutputPin = Knot->GetOutputPin();
	const int32 LinkCount = (InputPin != nullptr ? InputPin->LinkedTo.Num() : 0)
						  + (OutputPin != nullptr ? OutputPin->LinkedTo.Num() : 0);
	return LinkCount > 1;
}

bool CandidatePreservesEndpointKnotTangents(
	TConstArrayView<FVector2D> Candidate, const FRerouteEdge& Edge, const UEdGraphNode* OutputNode, const UEdGraphNode* InputNode
)
{
	if (Candidate.Num() < 3) { return false; }
	if (OutputNode != nullptr && OutputNode->IsA<UK2Node_Knot>())
	{
		const bool bCandidateReversesOutput = Candidate[1].X < Edge.OutputAnchor.X;
		if (bCandidateReversesOutput != (Edge.Tangents.Output == EKnotTangent::Reversed)) { return false; }
	}
	if (InputNode != nullptr && InputNode->IsA<UK2Node_Knot>())
	{
		const bool bCandidateReversesInput = Edge.InputAnchor.X < Candidate[Candidate.Num() - 2].X;
		if (bCandidateReversesInput != (Edge.Tangents.Input == EKnotTangent::Reversed)) { return false; }
	}
	return true;
}

[[nodiscard]]
bool ShouldCheckReservedRoute(const FRerouteEdge& Edge, const FReservedRoute& Reserved)
{
	if (Reserved.bExistingGeneratedRoute) { return true; }
	if (Edge.bExecution && !Reserved.bExecution) { return false; }
	return !(Edge.bExecution == Reserved.bExecution && Edge.StableKey < Reserved.StableKey);
}

enum class EBaselineHit : uint8
{
	Clear,
	Blocked,
	BudgetExhausted,
};

[[nodiscard]]
EBaselineHit BaselineCrossesReservedKnots(
	const FRouteGeometry& Baseline, const FReservedRoute& Reserved, FRoutePlanningBudget& Budget
)
{
	for (const FBox2D& ReservedKnot : Reserved.KnotBounds)
	{
		for (int32 SegmentIndex = 1; SegmentIndex < Baseline.RenderedPoints.Num(); ++SegmentIndex)
		{
			const FVector2D& Start = Baseline.RenderedPoints[SegmentIndex - 1];
			const FVector2D& End = Baseline.RenderedPoints[SegmentIndex];
			if (Budget.bSkipFarPairs && SegmentApartFromBox(Start, End, ReservedKnot, ApartMargin)) { continue; }
			if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { return EBaselineHit::BudgetExhausted; }
			if (SegmentIntersectsBox(Start, End, ReservedKnot)) { return EBaselineHit::Blocked; }
		}
	}
	return EBaselineHit::Clear;
}

bool BaselineHasBlockingInteraction(
	const FRouteGeometry& Baseline,
	const FRerouteEdge& Edge,
	TConstArrayView<FReservedRoute> ReservedRoutes,
	FRoutePlanningBudget& Budget
)
{
	for (const FReservedRoute& Reserved : ReservedRoutes)
	{
		if (!ShouldCheckReservedRoute(Edge, Reserved)) { continue; }
		if (!BoxesWithinDistance(Baseline.RenderedBounds, Reserved.InteractionBounds, 0.0)) { continue; }
		const EBaselineHit KnotHit = BaselineCrossesReservedKnots(Baseline, Reserved, Budget);
		if (KnotHit != EBaselineHit::Clear) { return KnotHit == EBaselineHit::Blocked; }
		if (RouteIntersectsReservedRoute(Baseline, Edge, Reserved, Budget)) { return true; }
		if (Budget.bExhausted) { return false; }
	}
	return false;
}

struct FRouteSearchInputs
{
	const FRerouteEdge& Edge;
	TConstArrayView<FRerouteObstacle> Obstacles;
	TConstArrayView<FRerouteObstacle> DirectObstacles;
	TConstArrayView<FReservedRoute> ReservedRoutes;
	const FRerouteSettings& Settings;
	double GridSize = 0.0;
};

struct FRouteSearchResult
{
	TArray<FVector2D> Waypoints;
	ERouteRequirement Requirement = ERouteRequirement::Optional;
	EDirectWireCondition DirectWire = EDirectWireCondition::ObstructedOrBackward;
	FString Failure;
};

struct FCandidateTerms
{
	int32 Order = 0;
	double Bonus = 0.0;
	ECandidateCleanup Cleanup = ECandidateCleanup::Simplify;
	double Clearance = 0.0;
};

struct FRouteCandidate
{
	TArray<FVector2D> Points;
	FCandidateTerms Terms;
	FRouteGeometry Geometry;
};

enum class ERouteDirection : uint8
{
	Forward,
	Backward
};

enum class ESeen : uint8
{
	First,
	Repeat
};

struct FColumnDrops
{
	double OutputX = 0.0;
	double InputX = 0.0;
};

struct FGutterCorridorFrame
{
	double OutputX = 0.0;
	double InputX = 0.0;
	double LeftLimit = 0.0;
	double Margin = 0.0;
};

struct FGutterPair
{
	double SourceLane = 0.0;
	double TargetLane = 0.0;
};

struct FChannelFrame
{
	ERouteDirection Direction = ERouteDirection::Forward;
	double OutputDirection = 1.0;
	double InputDirection = -1.0;
	double BaseOutputX = 0.0;
	double BaseInputX = 0.0;
	double PortLaneStep = 0.0;
	int32 CandidateCount = 0;
};

struct FChannelLane
{
	double RouteY = 0.0;
	double PortOffset = 0.0;
};

[[nodiscard]]
FString PointsText(TConstArrayView<FVector2D> Points)
{
	FString Text;
	for (const FVector2D& Point : Points)
	{
		Text += FString::Printf(TEXT("(%.0f,%.0f)"), Point.X, Point.Y);
	}
	return Text;
}

[[nodiscard]]
TArray<FVector2D> CleanCandidate(TArray<FVector2D> Points, const ECandidateCleanup Cleanup)
{
	if (Cleanup == ECandidateCleanup::KeepCollinear) { return RemoveRepeatedPoints(MoveTemp(Points)); }
	return SimplifyPolyline(MoveTemp(Points));
}

[[nodiscard]]
TArray<FVector2D> MergeSpans(TArray<FVector2D> Spans)
{
	Spans.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X; });
	TArray<FVector2D> Merged;
	for (const FVector2D& Span : Spans)
	{
		if (!Merged.IsEmpty() && Span.X <= Merged.Last().Y) { Merged.Last().Y = FMath::Max(Merged.Last().Y, Span.Y); }
		else
		{
			Merged.Add(Span);
		}
	}
	return Merged;
}

[[nodiscard]]
TOptional<double> NearestValue(TConstArrayView<double> Values, const double Target)
{
	double Best = TNumericLimits<double>::Max();
	for (const double Value : Values)
	{
		if (FMath::Abs(Value - Target) < FMath::Abs(Best - Target)) { Best = Value; }
	}
	if (Best < TNumericLimits<double>::Max()) { return Best; }
	return {};
}

[[nodiscard]]
bool IsStrictlyBetween(const double Value, const double Low, const double High)
{ return Value > Low && Value < High; }

template<typename ValueType>
[[nodiscard]]
ESeen MarkSeen(TSet<ValueType>& Seen, const ValueType& Value)
{
	bool bAlreadySeen = false;
	Seen.Add(Value, &bAlreadySeen);
	return bAlreadySeen ? ESeen::Repeat : ESeen::First;
}

[[nodiscard]]
const UEdGraphNode* PinOwnerNode(const UEdGraphPin* Pin)
{ return Pin != nullptr ? Pin->GetOwningNodeUnchecked() : nullptr; }

[[nodiscard]]
bool ShouldTraceEdge(const FRerouteEdge& Edge, const TArray<FString>* Trace)
{
	const FString TraceFilter = CVarDebugRouteTrace.GetValueOnAnyThread();
	return Trace != nullptr && !TraceFilter.IsEmpty() && Edge.StableKey.Contains(TraceFilter);
}

class FRouteSearch
{
public:
	FRouteSearch(const FRouteSearchInputs& Inputs, FRoutePlanningBudget& InBudget, TArray<FString>* InTrace);
	FRouteSearch(const FRouteSearch&) = delete;
	FRouteSearch& operator=(const FRouteSearch&) = delete;

	[[nodiscard]]
	FRouteSearchResult Run();

private:
	enum class EStep : uint8
	{
		Continue,
		Finished,
	};
	using FStep = EStep (FRouteSearch::*)();

	static constexpr int32 GutterCorridorFirstOrder = 2000;
	static constexpr int32 ColumnLaneFirstOrder = -1000;
	static constexpr int32 HomeChannelFirstOrder = -600;
	static constexpr int32 PreferredRouteOrder = -1;
	static constexpr int32 GutterRingLimit = 3;

	EStep StartTrace();
	EStep SkipUnroutedDataWire();
	EStep MeasureEndpointBounds();
	EStep CheckDirectWireObstruction();
	EStep CheckDirectWireNearMiss();
	EStep RecordDirectWireCondition();
	EStep CheckDirectWireConflicts();
	EStep ChooseRouteFamilies();
	EStep SkipWhenNoRouteNeeded();
	EStep RecordRouteRequirement();
	EStep KeepAmbiguousManualKnots();
	EStep CountBaselineCrossings();
	EStep FindOuterLanes();
	EStep CollectLaneRunsForColoring();
	EStep TryGutterCorridors();
	EStep TryColumnRule();
	EStep TryPreferredRoute();
	EStep TryChannels();
	EStep StopWhenCandidatesExhaustedBudget();
	EStep TakeBestRoute();
	EStep DescribeFailure();

	[[nodiscard]]
	EStep StopIfExhausted() const;

	[[nodiscard]]
	bool IsDirectWireObstructed();
	[[nodiscard]]
	bool IsDirectWireNearMiss();
	[[nodiscard]]
	TArray<FVector2D> BuildPreferredRoute() const;
	[[nodiscard]]
	bool IsStraightExecution() const;
	[[nodiscard]]
	bool OverlapsWireCorridor(const FBox2D& InflatedObstacle) const;

	[[nodiscard]]
	double ClearOfOutputNode(double X) const;
	[[nodiscard]]
	double ClearOfInputNode(double X) const;
	[[nodiscard]]
	double ClearOutputDrop(double X) const;
	[[nodiscard]]
	double ClearInputDrop(double X) const;
	[[nodiscard]]
	double ColorLane(double Lane, double FromX, double ToX, double Direction) const;
	[[nodiscard]]
	double SideOfMiddle(double Lane) const;
	[[nodiscard]]
	bool IsHomeLane(double Lane) const;
	[[nodiscard]]
	bool IsAnchorRow(double Lane) const;
	[[nodiscard]]
	bool IsReservedLane(int32 LaneIndex) const;
	[[nodiscard]]
	FCandidateTerms DefaultTerms(int32 Order) const;

	[[nodiscard]]
	bool CanUseGutterCorridors() const;
	[[nodiscard]]
	FGutterCorridorFrame MakeGutterCorridorFrame() const;
	[[nodiscard]]
	int32 TryGutterPair(const FGutterCorridorFrame& Frame, const FGutterPair& Pair, int32 FirstOrder);
	[[nodiscard]]
	TArray<FVector2D> CollectBlockedSpans(const FGutterPair& Pair, double Margin);
	[[nodiscard]]
	TArray<double> PickCorridors(const FGutterCorridorFrame& Frame, TConstArrayView<FVector2D> Merged) const;
	[[nodiscard]]
	TArray<double> FindCorridorCentres(double LeftLimit, TConstArrayView<FVector2D> Merged) const;
	[[nodiscard]]
	TOptional<double> CorridorCentre(double LeftLimit, double From, double To) const;
	[[nodiscard]]
	double RightOfSpans(double LeftLimit, TConstArrayView<FVector2D> Merged) const;
	[[nodiscard]]
	TArray<FVector2D> GutterCandidate(const FGutterCorridorFrame& Frame, const FGutterPair& Pair, double Corridor) const;

	[[nodiscard]]
	int32 ColumnRingCount() const;
	void AddPreferredLane(TArray<double>& Lanes) const;
	void AddHomeLanes(TArray<double>& Lanes) const;
	void AddGutterRings(TArray<double>& Lanes, int32 RingCount) const;
	void AddSnappedGutters(TArray<double>& Lanes) const;
	void AddOuterRings(TArray<double>& Lanes, int32 RingCount) const;
	[[nodiscard]]
	TArray<double> BackwardColumnLanes() const;
	[[nodiscard]]
	TArray<double> ForwardColumnLanes() const;
	[[nodiscard]]
	FColumnDrops BackwardColumnDrops() const;
	[[nodiscard]]
	FColumnDrops ForwardColumnDrops() const;
	void TryColumnLanes(TConstArrayView<double> Lanes, FColumnDrops Drops, ERouteDirection Direction);
	[[nodiscard]]
	TOptional<double> ResolveColumnLane(double RawLane, int32 LaneIndex, FColumnDrops Drops, ERouteDirection Direction) const;
	[[nodiscard]]
	TOptional<double> ResolveBackwardColumnLane(double RawLane, int32 LaneIndex, FColumnDrops Drops) const;
	[[nodiscard]]
	double ResolveForwardColumnLane(double RawLane, int32 LaneIndex, FColumnDrops Drops) const;
	[[nodiscard]]
	FCandidateTerms ColumnTerms(double RawLane, int32 LaneIndex) const;
	[[nodiscard]]
	TArray<FVector2D> ColumnCandidate(double Lane, FColumnDrops Drops, ERouteDirection Direction) const;
	[[nodiscard]]
	TArray<FVector2D> BackwardColumnCandidate(double Lane, FColumnDrops Drops) const;
	[[nodiscard]]
	TArray<FVector2D> ForwardColumnCandidate(double Lane, FColumnDrops Drops) const;

	[[nodiscard]]
	FChannelFrame MakeChannelFrame() const;
	[[nodiscard]]
	double ChannelTerminalStub(ERouteDirection Direction) const;
	void TryHomeSliceChannels(const FChannelFrame& Frame);
	void TryOuterChannels(const FChannelFrame& Frame);
	[[nodiscard]]
	FChannelLane OuterChannelLane(const FChannelFrame& Frame, int32 CandidateIndex) const;
	void ConsiderChannel(const FChannelFrame& Frame, const FChannelLane& Lane, const FCandidateTerms& Terms);

	void Consider(TArray<FVector2D> Points, const FCandidateTerms& Terms);
	void JudgeCrossings(FRouteCandidate Candidate);
	void Score(FRouteCandidate Candidate, int32 AddedCrossings);
	void RecordClearRoute(const FRouteCandidate& Candidate);
	void KeepIfBest(FRouteCandidate Candidate, double CandidateScore);
	[[nodiscard]]
	bool HasRoutableShape(TConstArrayView<FVector2D> Points) const;
	[[nodiscard]]
	bool ExceedsKnotLimit(const FRouteCandidate& Candidate) const;
	[[nodiscard]]
	TOptional<FString> FindCollision(const FRouteCandidate& Candidate);
	[[nodiscard]]
	TOptional<FString> FindSliceOrSelfCollision(const FRouteCandidate& Candidate);
	[[nodiscard]]
	TOptional<FString> FindKnotCollision(const FRouteCandidate& Candidate);
	[[nodiscard]]
	TOptional<FString> FindNodeCollision(const FRouteCandidate& Candidate);
	[[nodiscard]]
	int32 CountAddedCrossings(const TMap<FString, int32>& CandidateCounts) const;
	[[nodiscard]]
	int32 CountRemovedCrossings(const TMap<FString, int32>& CandidateCounts) const;
	[[nodiscard]]
	bool AddsCrossingsToUnobstructedWire(int32 AddedCrossings) const;
	[[nodiscard]]
	double RouteCost(const FRouteCandidate& Candidate, int32 AddedCrossings);
	[[nodiscard]]
	bool IsBetterThanBest(double CandidateScore, int32 Order) const;
	[[nodiscard]]
	FString FailureText() const;

	void TraceBudget(const TCHAR* Stage);
	void TraceEdge();
	void TraceLanes();
	void TraceReject(const FRouteCandidate& Candidate, const TCHAR* Reason);
	void TraceClear(const FRouteCandidate& Candidate, double CandidateScore, int32 AddedCrossings);

	const FRerouteEdge& Edge;
	TConstArrayView<FRerouteObstacle> Obstacles;
	TConstArrayView<FRerouteObstacle> DirectObstacles;
	TConstArrayView<FReservedRoute> ReservedRoutes;
	const FRerouteSettings& Settings;
	const double GridSize;
	FRoutePlanningBudget& Budget;
	TArray<FString>* Trace;
	const bool bTrace;
	const UEdGraphNode* const OutputNode;
	const UEdGraphNode* const InputNode;
	const double Clearance;
	const double Channel;
	const double GridStep;
	const bool bBackward;
	const bool bSliceLanes;
	const double HomeLaneClearance;
	const double MiddleY;
	const TArray<FVector2D> Baseline;

	FRouteSearchResult Result;
	FBox2D OutputBounds = FBox2D(EForceInit::ForceInit);
	FBox2D InputBounds = FBox2D(EForceInit::ForceInit);
	FRouteGeometry BaselineGeometry;
	bool bObstructed = false;
	bool bNearMiss = false;
	bool bWireConflict = false;
	bool bLongData = false;
	TArray<FVector2D> PreferredRoute;
	bool bHasPreferredRoute = false;
	bool bColumnRule = false;
	bool bDefectRoute = false;
	bool bNearMissOnly = false;
	bool bSearchRoutes = false;
	TMap<FString, int32> BaselineIntersectionCounts;
	double TopCandidate = 0.0;
	double BottomCandidate = 0.0;
	FLaneRuns LaneRuns;
	TArray<FVector2D> BestRoute;
	double BestScore = TNumericLimits<double>::Max();
	int32 BestOrder = MAX_int32;
	int32 MinimumRequiredKnots = MAX_int32;
	bool bFoundObstacleClearRoute = false;
	bool bRejectedCrossingRegression = false;
};

FRouteSearch::FRouteSearch(const FRouteSearchInputs& Inputs, FRoutePlanningBudget& InBudget, TArray<FString>* InTrace)
	: Edge(Inputs.Edge)
	, Obstacles(Inputs.Obstacles)
	, DirectObstacles(Inputs.DirectObstacles)
	, ReservedRoutes(Inputs.ReservedRoutes)
	, Settings(Inputs.Settings)
	, GridSize(Inputs.GridSize)
	, Budget(InBudget)
	, Trace(InTrace)
	, bTrace(ShouldTraceEdge(Inputs.Edge, InTrace))
	, OutputNode(PinOwnerNode(Inputs.Edge.OutputPin))
	, InputNode(PinOwnerNode(Inputs.Edge.InputPin))
	, Clearance(Inputs.Settings.ObstacleClearance)
	, Channel(FMath::Max(Inputs.Settings.ChannelSpacing, Inputs.GridSize))
	, GridStep(Inputs.GridSize > UE_DOUBLE_SMALL_NUMBER ? Inputs.GridSize : 1.0)
	, bBackward(IsBackwardRerouteEdge(Inputs.Edge, Inputs.Settings, Inputs.GridSize))
	, bSliceLanes(Inputs.Settings.AvoidOtherBranchPaths != ERoutesAvoidOtherBranchPaths::Off)
	, HomeLaneClearance(
		  Inputs.Settings.AvoidOtherBranchPaths == ERoutesAvoidOtherBranchPaths::OnWithCellClearance
			  ? FMath::Max(0.0, GridStep - 1.0)
			  : Inputs.Settings.ObstacleClearance
	  )
	, MiddleY((Inputs.Edge.OutputAnchor.Y + Inputs.Edge.InputAnchor.Y) * 0.5)
	, Baseline({ Inputs.Edge.OutputAnchor, Inputs.Edge.InputAnchor })
{
}

FRouteSearchResult FRouteSearch::Run()
{
	static constexpr FStep Steps[] = {
		&FRouteSearch::StartTrace,
		&FRouteSearch::SkipUnroutedDataWire,
		&FRouteSearch::MeasureEndpointBounds,
		&FRouteSearch::CheckDirectWireObstruction,
		&FRouteSearch::CheckDirectWireNearMiss,
		&FRouteSearch::RecordDirectWireCondition,
		&FRouteSearch::CheckDirectWireConflicts,
		&FRouteSearch::ChooseRouteFamilies,
		&FRouteSearch::SkipWhenNoRouteNeeded,
		&FRouteSearch::RecordRouteRequirement,
		&FRouteSearch::KeepAmbiguousManualKnots,
		&FRouteSearch::CountBaselineCrossings,
		&FRouteSearch::FindOuterLanes,
		&FRouteSearch::CollectLaneRunsForColoring,
		&FRouteSearch::TryGutterCorridors,
		&FRouteSearch::TryColumnRule,
		&FRouteSearch::TryPreferredRoute,
		&FRouteSearch::TryChannels,
		&FRouteSearch::StopWhenCandidatesExhaustedBudget,
		&FRouteSearch::TakeBestRoute,
		&FRouteSearch::DescribeFailure,
	};
	for (const FStep Step : Steps)
	{
		if ((this->*Step)() == EStep::Finished) { break; }
	}
	return MoveTemp(Result);
}

FRouteSearch::EStep FRouteSearch::StartTrace()
{
	TraceBudget(TEXT("start"));
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::SkipUnroutedDataWire()
{
	if (!Edge.bExecution && !Settings.bRouteDataWires) { return EStep::Finished; }
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::MeasureEndpointBounds()
{
	if (!Settings.bDropsClearEndpoints && !Settings.bGutterCorridorRoutes) { return EStep::Continue; }
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (Obstacle.Node == OutputNode && Obstacle.Bounds.bIsValid) { OutputBounds = Obstacle.Bounds; }
		if (Obstacle.Node == InputNode && Obstacle.Bounds.bIsValid) { InputBounds = Obstacle.Bounds; }
	}
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::CheckDirectWireObstruction()
{
	BaselineGeometry = MakeRouteGeometry(Baseline, Settings.WireCheckShape, Edge.Tangents);
	bObstructed = IsDirectWireObstructed();
	TraceBudget(TEXT("direct wire vs nodes"));
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::CheckDirectWireNearMiss()
{
	bNearMiss = IsDirectWireNearMiss();
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::RecordDirectWireCondition()
{
	Result.DirectWire = bBackward || bObstructed ? EDirectWireCondition::ObstructedOrBackward
												 : EDirectWireCondition::ForwardAndClear;
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::CheckDirectWireConflicts()
{
	bWireConflict = BaselineHasBlockingInteraction(BaselineGeometry, Edge, ReservedRoutes, Budget);
	TraceBudget(TEXT("direct wire vs wires"));
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::ChooseRouteFamilies()
{
	bLongData = !Edge.bExecution && Settings.bRouteDataWires && Edge.RankSpan >= Settings.LongDataWireRankThreshold;
	PreferredRoute = BuildPreferredRoute();
	bHasPreferredRoute = PreferredRoute.Num() >= 3 && IsOrthogonalPolyline(PreferredRoute);
	bColumnRule = Settings.bColumnReroutes && !Edge.ColumnSpans.IsEmpty() && !IsStraightExecution();
	bDefectRoute = bBackward || bObstructed || bWireConflict || bLongData || bHasPreferredRoute;
	TraceEdge();
	bNearMissOnly = bNearMiss && !bDefectRoute;
	bSearchRoutes = bDefectRoute || bNearMiss;
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::SkipWhenNoRouteNeeded()
{
	if (!bSearchRoutes && !bColumnRule) { return EStep::Finished; }
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::RecordRouteRequirement()
{
	Result.Requirement = bDefectRoute ? ERouteRequirement::Required : ERouteRequirement::Optional;
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::KeepAmbiguousManualKnots()
{
	if (!KnotHasAdditionalConnections(OutputNode) && !KnotHasAdditionalConnections(InputNode))
	{
		return EStep::Continue;
	}
	Result.Failure =
		TEXT("A multi-link manual reroute endpoint was preserved because its post-route tangent is ambiguous.");
	return EStep::Finished;
}

FRouteSearch::EStep FRouteSearch::CountBaselineCrossings()
{
	BaselineIntersectionCounts = CollectRouteIntersectionCounts(BaselineGeometry, Edge, ReservedRoutes, Budget);
	TraceBudget(TEXT("direct wire crossings"));
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::FindOuterLanes()
{
	TopCandidate = FMath::Min(Edge.OutputAnchor.Y, Edge.InputAnchor.Y) - Channel;
	BottomCandidate = FMath::Max(Edge.OutputAnchor.Y, Edge.InputAnchor.Y) + Channel;
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (!Obstacle.Bounds.bIsValid) { continue; }
		const FBox2D Inflated = Inflate(Obstacle.Bounds, Clearance);
		if (!OverlapsWireCorridor(Inflated)) { continue; }
		TopCandidate = FMath::Min(TopCandidate, Inflated.Min.Y - Channel);
		BottomCandidate = FMath::Max(BottomCandidate, Inflated.Max.Y + Channel);
	}
	TopCandidate = Snap(TopCandidate, GridSize);
	BottomCandidate = Snap(BottomCandidate, GridSize);
	TraceLanes();
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::CollectLaneRunsForColoring()
{
	if (Settings.bLaneIntervalColoring) { LaneRuns = CollectLaneRuns(ReservedRoutes); }
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::TryGutterCorridors()
{
	if (!CanUseGutterCorridors()) { return EStep::Continue; }
	const FGutterCorridorFrame Frame = MakeGutterCorridorFrame();
	int32 Order = GutterCorridorFirstOrder;
	for (const double SourceLane : Edge.OutputGutterLanesY)
	{
		for (const double TargetLane : Edge.InputGutterLanesY)
		{
			if (Budget.bExhausted || FMath::IsNearlyEqual(SourceLane, TargetLane)) { continue; }
			Order += TryGutterPair(Frame, FGutterPair{ SourceLane, TargetLane }, Order);
		}
	}
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::TryColumnRule()
{
	if (!bColumnRule) { return EStep::Continue; }
	if (bBackward) { TryColumnLanes(BackwardColumnLanes(), BackwardColumnDrops(), ERouteDirection::Backward); }
	else
	{
		TryColumnLanes(ForwardColumnLanes(), ForwardColumnDrops(), ERouteDirection::Forward);
	}
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::TryPreferredRoute()
{
	if (!bHasPreferredRoute) { return EStep::Continue; }
	FCandidateTerms Terms = DefaultTerms(PreferredRouteOrder);
	Terms.Bonus = PreferredRouteBonus;
	Consider(MoveTemp(PreferredRoute), Terms);
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::TryChannels()
{
	if (Edge.bValidatePreferredWaypointsOnly || !bSearchRoutes) { return EStep::Continue; }
	const FChannelFrame Frame = MakeChannelFrame();
	TryHomeSliceChannels(Frame);
	TryOuterChannels(Frame);
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::StopWhenCandidatesExhaustedBudget()
{
	TraceBudget(TEXT("candidates"));
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::TakeBestRoute()
{
	if (BestRoute.Num() < 2) { return EStep::Continue; }
	BestRoute.RemoveAt(BestRoute.Num() - 1);
	BestRoute.RemoveAt(0);
	Result.Waypoints = MoveTemp(BestRoute);
	return EStep::Finished;
}

FRouteSearch::EStep FRouteSearch::DescribeFailure()
{
	Result.Failure = FailureText();
	return EStep::Finished;
}

FRouteSearch::EStep FRouteSearch::StopIfExhausted() const
{ return Budget.bExhausted ? EStep::Finished : EStep::Continue; }

bool FRouteSearch::IsDirectWireObstructed()
{
	if (Settings.bObstructionLikeScorecard)
	{
		return RenderedPolylineEntersNodeInterior(BaselineGeometry, DirectObstacles, OutputNode, InputNode, Budget);
	}
	return RenderedPolylineIntersectsAnyObstacle(
		BaselineGeometry, DirectObstacles, FRouteWireEnds{ OutputNode, InputNode, Edge.Tangents, Baseline }, Clearance, Budget
	);
}

bool FRouteSearch::IsDirectWireNearMiss()
{
	if (!Settings.bObstructionLikeScorecard || !Settings.bNearMissNeedsFewerCrossings || bObstructed) { return false; }
	return RenderedPolylineIntersectsAnyObstacle(
		BaselineGeometry, DirectObstacles, FRouteWireEnds{ OutputNode, InputNode, Edge.Tangents, Baseline }, Clearance, Budget
	);
}

TArray<FVector2D> FRouteSearch::BuildPreferredRoute() const
{
	if (Edge.PreferredWaypoints.IsEmpty()) { return {}; }
	TArray<FVector2D> Route;
	Route.Reserve(Edge.PreferredWaypoints.Num() + 2);
	Route.Add(Edge.OutputAnchor);
	Route.Append(Edge.PreferredWaypoints);
	Route.Add(Edge.InputAnchor);
	return SimplifyPolyline(MoveTemp(Route));
}

bool FRouteSearch::IsStraightExecution() const
{
	return Edge.bExecution && Settings.bReplaceExclusiveSourceLink
		&& FMath::IsNearlyEqual(Edge.OutputAnchor.Y, Edge.InputAnchor.Y, 1.0);
}

bool FRouteSearch::OverlapsWireCorridor(const FBox2D& InflatedObstacle) const
{
	const double CorridorMinX = FMath::Min(Edge.OutputAnchor.X, Edge.InputAnchor.X) - Channel;
	const double CorridorMaxX = FMath::Max(Edge.OutputAnchor.X, Edge.InputAnchor.X) + Channel;
	return InflatedObstacle.Max.X >= CorridorMinX && InflatedObstacle.Min.X <= CorridorMaxX;
}

double FRouteSearch::ClearOfOutputNode(const double X) const
{
	if (!OutputBounds.bIsValid || X < OutputBounds.Min.X) { return X; }
	const double Minimum = OutputBounds.Max.X + RerouteKnotWidth * 0.5;
	return X >= Minimum ? X : FMath::CeilToDouble(Minimum / GridStep) * GridStep;
}

double FRouteSearch::ClearOfInputNode(const double X) const
{
	if (!InputBounds.bIsValid || X > InputBounds.Max.X) { return X; }
	const double Maximum = InputBounds.Min.X - RerouteKnotWidth * 0.5;
	return X <= Maximum ? X : FMath::FloorToDouble(Maximum / GridStep) * GridStep;
}

double FRouteSearch::ClearOutputDrop(const double X) const
{ return Settings.bDropsClearEndpoints ? ClearOfOutputNode(X) : X; }

double FRouteSearch::ClearInputDrop(const double X) const
{ return Settings.bDropsClearEndpoints ? ClearOfInputNode(X) : X; }

double FRouteSearch::ColorLane(const double Lane, const double FromX, const double ToX, const double Direction) const
{
	if (!Settings.bLaneIntervalColoring) { return Lane; }
	return FirstFreeLane(LaneRuns, Lane, FromX, ToX, Channel, Direction, Edge.OutputPin);
}

double FRouteSearch::SideOfMiddle(const double Lane) const { return Lane < MiddleY ? -1.0 : 1.0; }

bool FRouteSearch::IsHomeLane(const double Lane) const
{
	return bSliceLanes && Edge.HomeSliceLanesY.ContainsByPredicate([Lane](const double Home) { return Home == Lane; });
}

bool FRouteSearch::IsAnchorRow(const double Lane) const
{ return FMath::IsNearlyEqual(Lane, Edge.OutputAnchor.Y) || FMath::IsNearlyEqual(Lane, Edge.InputAnchor.Y); }

bool FRouteSearch::IsReservedLane(const int32 LaneIndex) const { return Edge.PreferredLaneY.IsSet() && LaneIndex == 0; }

FCandidateTerms FRouteSearch::DefaultTerms(const int32 Order) const
{
	FCandidateTerms Terms;
	Terms.Order = Order;
	Terms.Clearance = Clearance;
	return Terms;
}

bool FRouteSearch::CanUseGutterCorridors() const
{
	return Settings.bGutterCorridorRoutes && bSearchRoutes && !Edge.bValidatePreferredWaypointsOnly
		&& !Edge.OutputGutterLanesY.IsEmpty() && !Edge.InputGutterLanesY.IsEmpty()
		&& Edge.Tangents.Output != EKnotTangent::Reversed && Edge.Tangents.Input != EKnotTangent::Reversed;
}

FGutterCorridorFrame FRouteSearch::MakeGutterCorridorFrame() const
{
	FGutterCorridorFrame Frame;
	Frame.OutputX = ClearOfOutputNode(Snap(Edge.OutputAnchor.X + Channel, GridSize));
	Frame.InputX = ClearOfInputNode(Snap(Edge.InputAnchor.X - Channel, GridSize));
	Frame.LeftLimit = FMath::Min(Frame.OutputX, Frame.InputX);
	Frame.Margin = Clearance + SplineFlatteningTolerance + ApartMargin;
	return Frame;
}

int32 FRouteSearch::TryGutterPair(const FGutterCorridorFrame& Frame, const FGutterPair& Pair, const int32 FirstOrder)
{
	TArray<FVector2D> Blocked = CollectBlockedSpans(Pair, Frame.Margin);
	if (Budget.bExhausted) { return 0; }
	const TArray<double> Picks = PickCorridors(Frame, MergeSpans(MoveTemp(Blocked)));
	int32 Order = FirstOrder;
	for (const double Corridor : Picks)
	{
		Consider(GutterCandidate(Frame, Pair, Corridor), DefaultTerms(Order++));
	}
	return Picks.Num();
}

TArray<FVector2D> FRouteSearch::CollectBlockedSpans(const FGutterPair& Pair, const double Margin)
{
	const double Low = FMath::Min(Pair.SourceLane, Pair.TargetLane);
	const double High = FMath::Max(Pair.SourceLane, Pair.TargetLane);
	TArray<FVector2D> Blocked;
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (!Obstacle.Bounds.bIsValid) { continue; }
		if (Budget.ChargeOneComparison() == EComparisonBudget::Exhausted) { break; }
		const FBox2D Box = Inflate(Obstacle.Bounds, Margin);
		if (Box.Max.Y < Low || Box.Min.Y > High) { continue; }
		Blocked.Add(FVector2D(Box.Min.X, Box.Max.X));
	}
	return Blocked;
}

TArray<double> FRouteSearch::PickCorridors(const FGutterCorridorFrame& Frame, TConstArrayView<FVector2D> Merged) const
{
	const TArray<double> Corridors = FindCorridorCentres(Frame.LeftLimit, Merged);
	TArray<double> Picks;
	for (const double Near : { Frame.InputX, Frame.OutputX })
	{
		const TOptional<double> Nearest = NearestValue(Corridors, Near);
		if (Nearest.IsSet()) { Picks.AddUnique(Nearest.GetValue()); }
	}
	Picks.AddUnique(RightOfSpans(Frame.LeftLimit, Merged));
	return Picks;
}

TArray<double> FRouteSearch::FindCorridorCentres(const double LeftLimit, TConstArrayView<FVector2D> Merged) const
{
	TArray<double> Corridors;
	double Previous = LeftLimit;
	for (const FVector2D& Span : Merged)
	{
		const TOptional<double> Centre = CorridorCentre(LeftLimit, Previous, Span.X);
		if (Centre.IsSet()) { Corridors.Add(Centre.GetValue()); }
		Previous = FMath::Max(Previous, Span.Y);
	}
	return Corridors;
}

TOptional<double> FRouteSearch::CorridorCentre(const double LeftLimit, const double From, const double To) const
{
	const double Left = FMath::Max(From, LeftLimit);
	if (To - Left < 2.0 * GridStep) { return {}; }
	const double Centre = FMath::RoundToDouble((Left + To) * 0.5 / GridStep) * GridStep;
	if (!IsStrictlyBetween(Centre, Left, To)) { return {}; }
	return Centre;
}

double FRouteSearch::RightOfSpans(const double LeftLimit, TConstArrayView<FVector2D> Merged) const
{
	double Right = LeftLimit;
	for (const FVector2D& Span : Merged)
	{
		Right = FMath::Max(Right, Span.Y);
	}
	return FMath::CeilToDouble((FMath::Max(Right, LeftLimit) + GridStep) / GridStep) * GridStep;
}

TArray<FVector2D> FRouteSearch::GutterCandidate(const FGutterCorridorFrame& Frame, const FGutterPair& Pair, const double Corridor) const
{
	return TArray<FVector2D>{
		Edge.OutputAnchor,
		FVector2D(Frame.OutputX, Edge.OutputAnchor.Y),
		FVector2D(Frame.OutputX, Pair.SourceLane),
		FVector2D(Corridor, Pair.SourceLane),
		FVector2D(Corridor, Pair.TargetLane),
		FVector2D(Frame.InputX, Pair.TargetLane),
		FVector2D(Frame.InputX, Edge.InputAnchor.Y),
		Edge.InputAnchor,
	};
}

int32 FRouteSearch::ColumnRingCount() const
{ return FMath::Clamp(1 + ReservedRoutes.Num(), 1, MaxChannelCandidateCount / 2); }

void FRouteSearch::AddPreferredLane(TArray<double>& Lanes) const
{
	if (Edge.PreferredLaneY.IsSet()) { Lanes.AddUnique(Edge.PreferredLaneY.GetValue()); }
}

void FRouteSearch::AddHomeLanes(TArray<double>& Lanes) const
{
	if (!bSliceLanes) { return; }
	for (const double Home : Edge.HomeSliceLanesY)
	{
		Lanes.AddUnique(Home);
	}
}

void FRouteSearch::AddGutterRings(TArray<double>& Lanes, const int32 RingCount) const
{
	for (const double Gutter : Edge.GutterLanesY)
	{
		for (int32 Ring = 0; Ring < RingCount; ++Ring)
		{
			Lanes.AddUnique(Snap(Gutter + Ring * Channel, GridSize));
			Lanes.AddUnique(Snap(Gutter - Ring * Channel, GridSize));
		}
	}
}

void FRouteSearch::AddSnappedGutters(TArray<double>& Lanes) const
{
	for (const double Gutter : Edge.GutterLanesY)
	{
		Lanes.AddUnique(Snap(Gutter, GridSize));
	}
}

void FRouteSearch::AddOuterRings(TArray<double>& Lanes, const int32 RingCount) const
{
	for (int32 Ring = 0; Ring < RingCount; ++Ring)
	{
		Lanes.AddUnique(TopCandidate - Ring * Channel);
		Lanes.AddUnique(BottomCandidate + Ring * Channel);
	}
}

TArray<double> FRouteSearch::BackwardColumnLanes() const
{
	TArray<double> Lanes;
	AddPreferredLane(Lanes);
	AddHomeLanes(Lanes);
	AddGutterRings(Lanes, FMath::Min(ColumnRingCount(), GutterRingLimit));
	AddOuterRings(Lanes, ColumnRingCount());
	return Lanes;
}

TArray<double> FRouteSearch::ForwardColumnLanes() const
{
	TArray<double> Lanes;
	AddPreferredLane(Lanes);
	Lanes.AddUnique(Edge.OutputAnchor.Y);
	Lanes.AddUnique(Edge.InputAnchor.Y);
	AddHomeLanes(Lanes);
	AddSnappedGutters(Lanes);
	AddOuterRings(Lanes, ColumnRingCount());
	return Lanes;
}

FColumnDrops FRouteSearch::BackwardColumnDrops() const
{
	FColumnDrops Drops;
	Drops.OutputX = ClearOutputDrop(Snap(Edge.OutputAnchor.X + Channel, GridSize));
	Drops.InputX = ClearInputDrop(Snap(Edge.InputAnchor.X - Channel, GridSize));
	return Drops;
}

FColumnDrops FRouteSearch::ForwardColumnDrops() const
{
	const double FirstColumnLeft = Edge.ColumnSpans[0].X;
	const double LastColumnRight = Edge.ColumnSpans.Last().Y;
	const double OutputGap = FMath::Max(0.0, FirstColumnLeft - Edge.OutputAnchor.X);
	const double InputGap = FMath::Max(0.0, Edge.InputAnchor.X - LastColumnRight);
	const double OutputStubX = Snap(Edge.OutputAnchor.X + FMath::Min(Channel, OutputGap * 0.5), GridSize);
	const double InputStubX = Snap(Edge.InputAnchor.X - FMath::Min(Channel, InputGap * 0.5), GridSize);
	const double ClearedOutputX = ClearOutputDrop(OutputStubX);
	const double ClearedInputX = ClearInputDrop(InputStubX);
	FColumnDrops Drops;
	Drops.OutputX = ClearedOutputX <= FirstColumnLeft ? ClearedOutputX : OutputStubX;
	Drops.InputX = ClearedInputX >= LastColumnRight ? ClearedInputX : InputStubX;
	return Drops;
}

void FRouteSearch::TryColumnLanes(TConstArrayView<double> Lanes, const FColumnDrops Drops, const ERouteDirection Direction)
{
	TSet<double> TriedLanes;
	for (int32 LaneIndex = 0; LaneIndex < Lanes.Num() && !Budget.bExhausted; ++LaneIndex)
	{
		const TOptional<double> Lane = ResolveColumnLane(Lanes[LaneIndex], LaneIndex, Drops, Direction);
		if (!Lane.IsSet() || MarkSeen(TriedLanes, Lane.GetValue()) == ESeen::Repeat) { continue; }
		Consider(ColumnCandidate(Lane.GetValue(), Drops, Direction), ColumnTerms(Lanes[LaneIndex], LaneIndex));
	}
}

TOptional<double> FRouteSearch::ResolveColumnLane(
	const double RawLane, const int32 LaneIndex, const FColumnDrops Drops, const ERouteDirection Direction
) const
{
	if (Direction == ERouteDirection::Backward) { return ResolveBackwardColumnLane(RawLane, LaneIndex, Drops); }
	return ResolveForwardColumnLane(RawLane, LaneIndex, Drops);
}

TOptional<double> FRouteSearch::ResolveBackwardColumnLane(const double RawLane, const int32 LaneIndex, const FColumnDrops Drops) const
{
	const double Lane =
		IsReservedLane(LaneIndex) ? RawLane : ColorLane(RawLane, Drops.InputX, Drops.OutputX, SideOfMiddle(RawLane));
	if (IsAnchorRow(Lane)) { return {}; }
	return Lane;
}

double FRouteSearch::ResolveForwardColumnLane(const double RawLane, const int32 LaneIndex, const FColumnDrops Drops) const
{
	if (IsReservedLane(LaneIndex) || IsAnchorRow(RawLane)) { return RawLane; }
	return ColorLane(RawLane, Drops.OutputX, Drops.InputX, SideOfMiddle(RawLane));
}

FCandidateTerms FRouteSearch::ColumnTerms(const double RawLane, const int32 LaneIndex) const
{
	FCandidateTerms Terms = DefaultTerms(LaneIndex + ColumnLaneFirstOrder);
	Terms.Bonus = IsReservedLane(LaneIndex) ? 2.0 * PreferredRouteBonus : PreferredRouteBonus;
	Terms.Cleanup = ECandidateCleanup::KeepCollinear;
	Terms.Clearance = IsHomeLane(RawLane) ? HomeLaneClearance : Clearance;
	return Terms;
}

TArray<FVector2D> FRouteSearch::ColumnCandidate(const double Lane, const FColumnDrops Drops, const ERouteDirection Direction) const
{
	if (Direction == ERouteDirection::Backward) { return BackwardColumnCandidate(Lane, Drops); }
	return ForwardColumnCandidate(Lane, Drops);
}

TArray<FVector2D> FRouteSearch::BackwardColumnCandidate(const double Lane, const FColumnDrops Drops) const
{
	TArray<FVector2D> Candidate{
		Edge.OutputAnchor,
		FVector2D(Drops.OutputX, Edge.OutputAnchor.Y),
		FVector2D(Drops.OutputX, Lane),
	};
	for (int32 SpanIndex = Edge.ColumnSpans.Num() - 1; SpanIndex >= 0; --SpanIndex)
	{
		Candidate.Add(FVector2D(Edge.ColumnSpans[SpanIndex].Y, Lane));
		Candidate.Add(FVector2D(Edge.ColumnSpans[SpanIndex].X, Lane));
	}
	Candidate.Add(FVector2D(Drops.InputX, Lane));
	Candidate.Add(FVector2D(Drops.InputX, Edge.InputAnchor.Y));
	Candidate.Add(Edge.InputAnchor);
	return Candidate;
}

TArray<FVector2D> FRouteSearch::ForwardColumnCandidate(const double Lane, const FColumnDrops Drops) const
{
	TArray<FVector2D> Candidate{ Edge.OutputAnchor };
	if (!FMath::IsNearlyEqual(Lane, Edge.OutputAnchor.Y))
	{
		Candidate.Add(FVector2D(Drops.OutputX, Edge.OutputAnchor.Y));
		Candidate.Add(FVector2D(Drops.OutputX, Lane));
	}
	for (const FVector2D& Span : Edge.ColumnSpans)
	{
		Candidate.Add(FVector2D(Span.X, Lane));
		Candidate.Add(FVector2D(Span.Y, Lane));
	}
	if (!FMath::IsNearlyEqual(Lane, Edge.InputAnchor.Y))
	{
		Candidate.Add(FVector2D(Drops.InputX, Lane));
		Candidate.Add(FVector2D(Drops.InputX, Edge.InputAnchor.Y));
	}
	Candidate.Add(Edge.InputAnchor);
	return Candidate;
}

FChannelFrame FRouteSearch::MakeChannelFrame() const
{
	FChannelFrame Frame;
	Frame.Direction = Edge.InputAnchor.X <= Edge.OutputAnchor.X ? ERouteDirection::Backward : ERouteDirection::Forward;
	const double TerminalStub = ChannelTerminalStub(Frame.Direction);
	Frame.OutputDirection = Edge.Tangents.Output == EKnotTangent::Reversed ? -1.0 : 1.0;
	Frame.InputDirection = Edge.Tangents.Input == EKnotTangent::Reversed ? 1.0 : -1.0;
	const double OutputStubX = Snap(Edge.OutputAnchor.X + Frame.OutputDirection * TerminalStub, GridSize);
	const double InputStubX = Snap(Edge.InputAnchor.X + Frame.InputDirection * TerminalStub, GridSize);
	Frame.BaseOutputX = Edge.Tangents.Output == EKnotTangent::Reversed ? OutputStubX : ClearOutputDrop(OutputStubX);
	Frame.BaseInputX = Edge.Tangents.Input == EKnotTangent::Reversed ? InputStubX : ClearInputDrop(InputStubX);
	Frame.PortLaneStep = FMath::Max(Channel, Snap(RerouteKnotWidth + Channel, GridSize));
	Frame.CandidateCount = FMath::Clamp(2 + ReservedRoutes.Num() * 2, 2, MaxChannelCandidateCount);
	return Frame;
}

double FRouteSearch::ChannelTerminalStub(const ERouteDirection Direction) const
{
	if (Direction == ERouteDirection::Backward) { return Channel; }
	const double HalfAvailableGap = (Edge.InputAnchor.X - Edge.OutputAnchor.X - GridSize) * 0.5;
	return FMath::Min(Channel, FMath::Max(0.0, FMath::FloorToDouble(HalfAvailableGap / GridSize) * GridSize));
}

void FRouteSearch::TryHomeSliceChannels(const FChannelFrame& Frame)
{
	if (!bSliceLanes) { return; }
	for (int32 HomeIndex = 0; HomeIndex < Edge.HomeSliceLanesY.Num() && !Budget.bExhausted; ++HomeIndex)
	{
		FCandidateTerms Terms = DefaultTerms(HomeIndex + HomeChannelFirstOrder);
		Terms.Clearance = HomeLaneClearance;
		ConsiderChannel(Frame, FChannelLane{ Edge.HomeSliceLanesY[HomeIndex], 0.0 }, Terms);
	}
}

void FRouteSearch::TryOuterChannels(const FChannelFrame& Frame)
{
	TSet<FVector2D> TriedChannels;
	for (int32 CandidateIndex = 0; CandidateIndex < Frame.CandidateCount && !Budget.bExhausted; ++CandidateIndex)
	{
		const FChannelLane Lane = OuterChannelLane(Frame, CandidateIndex);
		if (MarkSeen(TriedChannels, FVector2D(Lane.RouteY, Lane.PortOffset)) == ESeen::Repeat) { continue; }
		ConsiderChannel(Frame, Lane, DefaultTerms(CandidateIndex));
	}
}

FChannelLane FRouteSearch::OuterChannelLane(const FChannelFrame& Frame, const int32 CandidateIndex) const
{
	const bool bTop = CandidateIndex % 2 == 0;
	const int32 ChannelRing = CandidateIndex / 2;
	FChannelLane Lane;
	Lane.PortOffset = Frame.Direction == ERouteDirection::Backward ? CandidateIndex * Frame.PortLaneStep : 0.0;
	const double RawY = bTop ? TopCandidate - ChannelRing * Channel : BottomCandidate + ChannelRing * Channel;
	const double FromX = Frame.BaseOutputX + Frame.OutputDirection * Lane.PortOffset;
	const double ToX = Frame.BaseInputX + Frame.InputDirection * Lane.PortOffset;
	Lane.RouteY = ColorLane(RawY, FromX, ToX, bTop ? -1.0 : 1.0);
	return Lane;
}

void FRouteSearch::ConsiderChannel(const FChannelFrame& Frame, const FChannelLane& Lane, const FCandidateTerms& Terms)
{
	const double OutputChannelX = Frame.BaseOutputX + Frame.OutputDirection * Lane.PortOffset;
	const double InputChannelX = Frame.BaseInputX + Frame.InputDirection * Lane.PortOffset;
	if (Frame.Direction == ERouteDirection::Forward && OutputChannelX >= InputChannelX) { return; }
	TArray<FVector2D> Candidate{
		Edge.OutputAnchor,
		FVector2D(OutputChannelX, Edge.OutputAnchor.Y),
		FVector2D(OutputChannelX, Lane.RouteY),
		FVector2D(InputChannelX, Lane.RouteY),
		FVector2D(InputChannelX, Edge.InputAnchor.Y),
		Edge.InputAnchor,
	};
	Consider(MoveTemp(Candidate), Terms);
}

void FRouteSearch::Consider(TArray<FVector2D> Points, const FCandidateTerms& Terms)
{
	if (Budget.bExhausted) { return; }
	FRouteCandidate Candidate{ CleanCandidate(MoveTemp(Points), Terms.Cleanup), Terms, {} };
	if (!HasRoutableShape(Candidate.Points))
	{
		TraceReject(Candidate, TEXT("shape"));
		return;
	}
	Candidate.Geometry = MakeRouteGeometry(Candidate.Points, Settings.WireCheckShape, Edge.Tangents);
	const TOptional<FString> Collision = FindCollision(Candidate);
	if (Collision.IsSet())
	{
		TraceReject(Candidate, *Collision.GetValue());
		return;
	}
	RecordClearRoute(Candidate);
	if (ExceedsKnotLimit(Candidate))
	{
		TraceReject(Candidate, TEXT("too-many-knots"));
		return;
	}
	JudgeCrossings(MoveTemp(Candidate));
}

void FRouteSearch::JudgeCrossings(FRouteCandidate Candidate)
{
	const TMap<FString, int32> CandidateCounts =
		CollectRouteIntersectionCounts(Candidate.Geometry, Edge, ReservedRoutes, Budget);
	if (Budget.bExhausted) { return; }
	const int32 AddedCrossings = CountAddedCrossings(CandidateCounts);
	if (AddsCrossingsToUnobstructedWire(AddedCrossings))
	{
		TraceReject(Candidate, TEXT("adds-crossings"));
		bRejectedCrossingRegression = true;
		return;
	}
	if (bNearMissOnly && CountRemovedCrossings(CandidateCounts) == 0)
	{
		TraceReject(Candidate, TEXT("near-miss-no-gain"));
		return;
	}
	Score(MoveTemp(Candidate), AddedCrossings);
}

void FRouteSearch::Score(FRouteCandidate Candidate, const int32 AddedCrossings)
{
	double CandidateScore = RouteCost(Candidate, AddedCrossings);
	if (Budget.bExhausted) { return; }
	CandidateScore -= Candidate.Terms.Bonus;
	TraceClear(Candidate, CandidateScore, AddedCrossings);
	KeepIfBest(MoveTemp(Candidate), CandidateScore);
}

void FRouteSearch::RecordClearRoute(const FRouteCandidate& Candidate)
{
	bFoundObstacleClearRoute = true;
	MinimumRequiredKnots = FMath::Min(MinimumRequiredKnots, Candidate.Points.Num() - 2);
}

void FRouteSearch::KeepIfBest(FRouteCandidate Candidate, const double CandidateScore)
{
	if (!IsBetterThanBest(CandidateScore, Candidate.Terms.Order)) { return; }
	BestScore = CandidateScore;
	BestOrder = Candidate.Terms.Order;
	BestRoute = MoveTemp(Candidate.Points);
}

bool FRouteSearch::ExceedsKnotLimit(const FRouteCandidate& Candidate) const
{ return Candidate.Points.Num() - 2 > Settings.MaxKnotsPerWire; }

bool FRouteSearch::HasRoutableShape(TConstArrayView<FVector2D> Points) const
{
	return Points.Num() >= 3 && IsOrthogonalPolyline(Points)
		&& CandidatePreservesEndpointKnotTangents(Points, Edge, OutputNode, InputNode);
}

TOptional<FString> FRouteSearch::FindCollision(const FRouteCandidate& Candidate)
{
	TOptional<FString> Collision = FindSliceOrSelfCollision(Candidate);
	if (!Collision.IsSet()) { Collision = FindKnotCollision(Candidate); }
	if (!Collision.IsSet()) { Collision = FindNodeCollision(Candidate); }
	return Collision;
}

TOptional<FString> FRouteSearch::FindSliceOrSelfCollision(const FRouteCandidate& Candidate)
{
	if (bSliceLanes && RenderedPolylineEntersBoxes(Candidate.Geometry, Edge.ForeignSliceBoxes))
	{
		return FString(TEXT("foreign-slice"));
	}
	if (RenderedPolylineSelfIntersects(Candidate.Geometry, Budget) || Budget.bExhausted)
	{
		return FString(TEXT("self-crossing"));
	}
	return {};
}

TOptional<FString> FRouteSearch::FindKnotCollision(const FRouteCandidate& Candidate)
{
	FString KnotHit;
	if (!CandidateKnotBoundsCollide(Candidate.Geometry, Obstacles, ReservedRoutes, Budget, bTrace ? &KnotHit : nullptr)
		&& !Budget.bExhausted)
	{
		return {};
	}
	return FString::Printf(TEXT("knot-collision %s"), *KnotHit);
}

TOptional<FString> FRouteSearch::FindNodeCollision(const FRouteCandidate& Candidate)
{
	const UEdGraphNode* HitNode = nullptr;
	if (!RenderedPolylineIntersectsAnyObstacle(
			Candidate.Geometry,
			Obstacles,
			FRouteWireEnds{ OutputNode, InputNode, Edge.Tangents, Candidate.Points },
			Candidate.Terms.Clearance,
			Budget,
			&HitNode
		)
		&& !Budget.bExhausted)
	{
		return {};
	}
	return FString::Printf(TEXT("hits %s"), HitNode != nullptr ? *HitNode->GetName() : TEXT("?"));
}

int32 FRouteSearch::CountAddedCrossings(const TMap<FString, int32>& CandidateCounts) const
{
	int32 AddedCrossings = 0;
	for (const TPair<FString, int32>& CandidateIntersection : CandidateCounts)
	{
		AddedCrossings +=
			FMath::Max(0, CandidateIntersection.Value - BaselineIntersectionCounts.FindRef(CandidateIntersection.Key));
	}
	return AddedCrossings;
}

int32 FRouteSearch::CountRemovedCrossings(const TMap<FString, int32>& CandidateCounts) const
{
	int32 RemovedCrossings = 0;
	for (const TPair<FString, int32>& BaselineIntersection : BaselineIntersectionCounts)
	{
		RemovedCrossings += FMath::Max(0, BaselineIntersection.Value - CandidateCounts.FindRef(BaselineIntersection.Key));
	}
	return RemovedCrossings;
}

bool FRouteSearch::AddsCrossingsToUnobstructedWire(const int32 AddedCrossings) const
{ return AddedCrossings > 0 && !bObstructed; }

double FRouteSearch::RouteCost(const FRouteCandidate& Candidate, const int32 AddedCrossings)
{
	const ESegmentPairs SegmentPairs = Settings.bLaneIntervalColoring ? ESegmentPairs::Skip : ESegmentPairs::Check;
	double Cost = Candidate.Geometry.RenderedLength
				+ RouteInteractionCost(Candidate.Geometry, ReservedRoutes, Channel, Budget, SegmentPairs)
				+ AddedCrossingCost(AddedCrossings);
	if (Settings.bLaneIntervalColoring) { Cost += LaneRunCost(Candidate.Points, LaneRuns, Channel, Edge.OutputPin); }
	return Cost;
}

bool FRouteSearch::IsBetterThanBest(const double CandidateScore, const int32 Order) const
{
	return CandidateScore < BestScore - UE_DOUBLE_SMALL_NUMBER
		|| (FMath::IsNearlyEqual(CandidateScore, BestScore) && Order < BestOrder);
}

FString FRouteSearch::FailureText() const
{
	if (bRejectedCrossingRegression)
	{
		return TEXT(
			"Every route within the configured knot limit would add a crossing, and the direct wire is clear of nodes."
		);
	}
	if (bFoundObstacleClearRoute && MinimumRequiredKnots != MAX_int32)
	{
		return FString::Printf(
			TEXT("The safe route needs %d knots, exceeding the configured limit of %d."), MinimumRequiredKnots, Settings.MaxKnotsPerWire
		);
	}
	return TEXT("No deterministic routing channel clears the measured node and reserved wire obstacles.");
}

void FRouteSearch::TraceBudget(const TCHAR* Stage)
{
	if (!bTrace) { return; }
	Trace->Add(
		FString::Printf(
			TEXT("Trace budget after %s: %d left%s"),
			Stage,
			Budget.RemainingComparisons,
			Budget.bExhausted ? TEXT(", exhausted") : TEXT("")
		)
	);
}

void FRouteSearch::TraceEdge()
{
	if (!bTrace) { return; }
	const FString PreferredLane =
		Edge.PreferredLaneY.IsSet() ? FString::Printf(TEXT("%.0f"), Edge.PreferredLaneY.GetValue()) : FString(TEXT("-"));
	Trace->Add(
		FString::Printf(
			TEXT("Trace %s: out (%.0f,%.0f) in (%.0f,%.0f) backward %d obstructed %d wire-conflict %d long-data %d preferred %d column-rule %d spans %d gutters %d lane %s"),
			*Edge.StableKey.Right(60),
			Edge.OutputAnchor.X,
			Edge.OutputAnchor.Y,
			Edge.InputAnchor.X,
			Edge.InputAnchor.Y,
			bBackward,
			bObstructed,
			bWireConflict,
			bLongData,
			bHasPreferredRoute,
			bColumnRule,
			Edge.ColumnSpans.Num(),
			Edge.GutterLanesY.Num(),
			*PreferredLane
		)
	);
}

void FRouteSearch::TraceLanes()
{
	if (!bTrace) { return; }
	Trace->Add(
		FString::Printf(
			TEXT("Trace lanes: top %.0f bottom %.0f channel %.0f reserved %d"),
			TopCandidate,
			BottomCandidate,
			Channel,
			ReservedRoutes.Num()
		)
	);
}

void FRouteSearch::TraceReject(const FRouteCandidate& Candidate, const TCHAR* Reason)
{
	if (!bTrace) { return; }
	Trace->Add(
		FString::Printf(
			TEXT("Trace order %d: %s %s (budget %d left)"),
			Candidate.Terms.Order,
			Reason,
			*PointsText(Candidate.Points),
			Budget.RemainingComparisons
		)
	);
}

void FRouteSearch::TraceClear(const FRouteCandidate& Candidate, const double CandidateScore, const int32 AddedCrossings)
{
	if (!bTrace) { return; }
	Trace->Add(
		FString::Printf(
			TEXT("Trace order %d: clear, score %.0f, crossings +%d %s"),
			Candidate.Terms.Order,
			CandidateScore,
			AddedCrossings,
			*PointsText(Candidate.Points)
		)
	);
}

struct FRouteSearchRun
{
	FRouteSearchResult Result;
	FRoutePlanningBudget Budget;
};

[[nodiscard]]
FRouteSearchRun RunRouteSearch(const FRouteSearchInputs& Inputs, FRoutePlanningBudget Budget, TArray<FString>& Diagnostics)
{
	FRouteSearchResult Result = FRouteSearch(Inputs, Budget, &Diagnostics).Run();
	return FRouteSearchRun{ MoveTemp(Result), Budget };
}

[[nodiscard]]
bool ShouldRetrySkippingFarPairs(const FRouteSearchInputs& Inputs, const FRouteSearchRun& First)
{
	const FRerouteSettings& Settings = Inputs.Settings;
	const bool bBackwardAllowed = !Settings.bRetryBackwardOnly
							   || IsBackwardRerouteEdge(Inputs.Edge, Settings, Inputs.GridSize);
	return First.Budget.bExhausted && Settings.bRetryObstructedSkipFar && !First.Budget.bSkipFarPairs
		&& First.Result.DirectWire == EDirectWireCondition::ObstructedOrBackward && bBackwardAllowed;
}

[[nodiscard]]
bool IsUsableRetry(const FRouteSearchRun& Retry)
{ return !Retry.Budget.bExhausted && Retry.Result.DirectWire == EDirectWireCondition::ObstructedOrBackward; }

[[nodiscard]]
FRouteSearchRun SearchRoute(const FRouteSearchInputs& Inputs, const int32 ComparisonBudget, TArray<FString>& Diagnostics)
{
	FRoutePlanningBudget FirstBudget(ComparisonBudget);
	FirstBudget.bSkipFarPairs = Inputs.Settings.bSkipFarSegmentPairs;
	FRouteSearchRun First = RunRouteSearch(Inputs, FirstBudget, Diagnostics);
	if (!ShouldRetrySkippingFarPairs(Inputs, First)) { return First; }
	FRoutePlanningBudget RetryBudget(ComparisonBudget);
	RetryBudget.bSkipFarPairs = true;
	FRouteSearchRun Retry = RunRouteSearch(Inputs, RetryBudget, Diagnostics);
	return IsUsableRetry(Retry) ? Retry : First;
}

FGuid MakeDeterministicGuid(const FString& StableKey, const int32 WaypointIndex, const UEdGraph& Graph)
{
	int32 Salt = 0;
	while (true)
	{
		const FString Seed = FString::Printf(TEXT("%s|%d|%d"), *StableKey, WaypointIndex, Salt);
		const FGuid Candidate(
			FCrc::StrCrc32(*(Seed + TEXT("|A"))),
			FCrc::StrCrc32(*(Seed + TEXT("|B"))),
			FCrc::StrCrc32(*(Seed + TEXT("|C"))),
			FCrc::StrCrc32(*(Seed + TEXT("|D")))
		);
		const bool bCollision = Graph.Nodes.ContainsByPredicate([&Candidate](const TObjectPtr<UEdGraphNode>& Node)
																{ return Node && Node->NodeGuid == Candidate; });
		if (!bCollision) { return Candidate; }
		++Salt;
	}
}

bool HasExactMutualLink(const UEdGraphPin& First, const UEdGraphPin& Second)
{
	if (First.WasTrashed() || Second.WasTrashed()) { return false; }
	int32 ForwardReferences = 0;
	for (const UEdGraphPin* LinkedPin : First.LinkedTo)
	{
		if (LinkedPin == &Second) { ++ForwardReferences; }
	}
	int32 ReverseReferences = 0;
	for (const UEdGraphPin* LinkedPin : Second.LinkedTo)
	{
		if (LinkedPin == &First) { ++ReverseReferences; }
	}
	return ForwardReferences == 1 && ReverseReferences == 1;
}

UEdGraphPin* ResolveLivePin(const TWeakObjectPtr<UEdGraphNode>& Node, const FGuid& PinId)
{
	UEdGraphNode* LiveNode = Node.Get();
	if (LiveNode == nullptr || !PinId.IsValid()) { return nullptr; }
	for (UEdGraphPin* Pin : LiveNode->Pins)
	{
		if (Pin != nullptr && !Pin->WasTrashed() && Pin->GetOwningNodeUnchecked() == LiveNode && Pin->PinId == PinId)
		{
			return Pin;
		}
	}
	return nullptr;
}

bool CanStageDirectConnection(
	const UEdGraphSchema_K2& Schema,
	UEdGraphPin& First,
	UEdGraphPin& Second,
	const EPinLinkReplacement SecondPinLink,
	ECanCreateConnectionResponse* OutResponse = nullptr,
	const EPinLinkReplacement FirstPinLink = EPinLinkReplacement::Keep
)
{
	const FPinConnectionResponse Response = Schema.CanCreateConnection(&First, &Second);
	if (OutResponse != nullptr) { *OutResponse = Response.Response.GetValue(); }
	return Response.Response == CONNECT_RESPONSE_MAKE
		|| (SecondPinLink == EPinLinkReplacement::MayReplace && Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_B)
		|| (FirstPinLink == EPinLinkReplacement::MayReplace && Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_A);
}

void RemoveFailedKnots(UEdGraph& Graph, TArray<UK2Node_Knot*>& Knots)
{
	for (UK2Node_Knot* Knot : Knots)
	{
		if (!Knot) { continue; }
		if (UEdGraphPin* InputPin = Knot->GetInputPin()) { InputPin->BreakAllPinLinks(false, false); }
		if (UEdGraphPin* OutputPin = Knot->GetOutputPin()) { OutputPin->BreakAllPinLinks(false, false); }
		Graph.Nodes.RemoveSingle(Knot);
	}
	Knots.Reset();
}

[[nodiscard]]
ETopologyRestoration RestoreOriginalDirectLink(UEdGraph& Graph, const FPlannedReroute& Route, TArray<UK2Node_Knot*>& FailedKnots)
{
	RemoveFailedKnots(Graph, FailedKnots);
	UEdGraphPin* OutputPin = ResolveLivePin(Route.OutputNode, Route.OutputPinId);
	UEdGraphPin* InputPin = ResolveLivePin(Route.InputNode, Route.InputPinId);
	if (OutputPin == nullptr || InputPin == nullptr) { return ETopologyRestoration::Failed; }
	if (HasExactMutualLink(*OutputPin, *InputPin)) { return ETopologyRestoration::Intact; }

	OutputPin->Modify(false);
	InputPin->Modify(false);
	OutputPin->LinkedTo.Remove(InputPin);
	InputPin->LinkedTo.Remove(OutputPin);
	OutputPin->MakeLinkTo(InputPin, false);
	return HasExactMutualLink(*OutputPin, *InputPin) ? ETopologyRestoration::Intact : ETopologyRestoration::Failed;
}

UK2Node_Knot* CreateTransactionNeutralKnot(UEdGraph& Graph, const FVector2D& TopLeft)
{
	EObjectFlags ObjectFlags = RF_Transactional;
	if (Graph.HasAnyFlags(RF_Transient)) { ObjectFlags |= RF_Transient; }
	UK2Node_Knot* Knot = NewObject<UK2Node_Knot>(&Graph, NAME_None, ObjectFlags);
	if (!Knot) { return nullptr; }
	Graph.Nodes.Add(Knot);
	Knot->CreateNewGuid();
	Knot->PostPlacedNewNode();
	Knot->AllocateDefaultPins();
	Knot->NodePosX = FMath::RoundToInt(TopLeft.X);
	Knot->NodePosY = FMath::RoundToInt(TopLeft.Y);
	return Knot;
}

enum class EInstall : uint8
{
	Installed,
	Refused,
};

struct FInstallOutcome
{
	EInstall Install = EInstall::Refused;
	ETopologyRestoration Topology = ETopologyRestoration::Intact;
	FString Failure;
	TArray<UK2Node_Knot*> Knots;
};

[[nodiscard]]
FInstallOutcome RefusedInstall(FString Failure)
{
	FInstallOutcome Outcome;
	Outcome.Failure = MoveTemp(Failure);
	return Outcome;
}

[[nodiscard]]
FInstallOutcome InstalledOutcome(TArray<UK2Node_Knot*> Knots)
{
	FInstallOutcome Outcome;
	Outcome.Install = EInstall::Installed;
	Outcome.Knots = MoveTemp(Knots);
	return Outcome;
}

constexpr TCHAR SnappedEndpointRefusal[] =
	TEXT("A route endpoint pin is snapped to another node; the direct link was kept.");

[[nodiscard]]
bool HasSnappedEndpoint(const UEdGraphPin* OutputPin, const UEdGraphPin* InputPin)
{ return (OutputPin != nullptr && OutputPin->IsSnapped()) || (InputPin != nullptr && InputPin->IsSnapped()); }

[[nodiscard]]
bool IsRoutableDirectLink(
	const UEdGraphPin* OutputPin, const UEdGraphPin* InputPin, const FRerouteEdge& Edge, const EMergeInputs MergeInputs
)
{
	if (OutputPin == nullptr || InputPin == nullptr) { return false; }
	if (OutputPin->GetOwningNode()->IsAutomaticallyPlacedGhostNode() || InputPin->GetOwningNode()->IsAutomaticallyPlacedGhostNode())
	{
		return false;
	}
	const bool bMergeInput =MergeInputs == EMergeInputs::Allow && Edge.bExecution && InputPin->LinkedTo.Num() > 1;
	return (InputPin->LinkedTo.Num() == 1 || bMergeInput) && HasExactMutualLink(*OutputPin, *InputPin);
}

[[nodiscard]]
TOptional<FString> SpawnRouteKnots(
	UEdGraph& Graph, const FPlannedReroute& Route, const FEdGraphPinType& PinType, TArray<UK2Node_Knot*>& Knots
)
{
	Knots.Reserve(Route.Waypoints.Num());
	for (int32 Index = 0; Index < Route.Waypoints.Num(); ++Index)
	{
		const FVector2D TopLeft = Route.Waypoints[Index] - FVector2D(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
		UK2Node_Knot* Knot = CreateTransactionNeutralKnot(Graph, TopLeft);
		if (!Knot) { return FString(TEXT("Unreal failed to spawn a knot node.")); }
		Knot->NodeGuid = MakeDeterministicGuid(Route.Edge.StableKey, Index, Graph);
		Knot->GetInputPin()->PinType = PinType;
		Knot->GetOutputPin()->PinType = PinType;
		Knots.Add(Knot);
	}
	return {};
}

[[nodiscard]]
TOptional<FString> BoundaryStagingFailure(
	const UEdGraphSchema_K2& Schema,
	UEdGraphPin& OutputPin,
	UEdGraphPin& InputPin,
	const TConstArrayView<UK2Node_Knot*> Knots,
	const ESourceLinkReplacement SourceLinkReplacement
)
{
	ECanCreateConnectionResponse SourceResponse = CONNECT_RESPONSE_DISALLOW;
	ECanCreateConnectionResponse DestinationResponse = CONNECT_RESPONSE_DISALLOW;
	const bool bMayReplaceSourceLink = SourceLinkReplacement == ESourceLinkReplacement::ReplaceExclusive
									&& OutputPin.LinkedTo.Num() == 1 && OutputPin.LinkedTo[0] == &InputPin;
	const bool bCanStageSource = CanStageDirectConnection(
		Schema,
		OutputPin,
		*Knots[0]->GetInputPin(),
		EPinLinkReplacement::Keep,
		&SourceResponse,
		bMayReplaceSourceLink ? EPinLinkReplacement::MayReplace : EPinLinkReplacement::Keep
	);
	const bool bCanStageDestination = CanStageDirectConnection(
		Schema, *Knots.Last()->GetOutputPin(), InputPin, EPinLinkReplacement::MayReplace, &DestinationResponse
	);
	if (bCanStageSource && bCanStageDestination) { return {}; }
	return FString::Printf(
		TEXT(
			"The K2 schema rejected a staged boundary connection (source response %d, destination response %d); "
			"the exact original direct link was never replaced."
		),
		static_cast<int32>(SourceResponse),
		static_cast<int32>(DestinationResponse)
	);
}

[[nodiscard]]
TOptional<FString> InternalStagingFailure(const UEdGraphSchema_K2& Schema, const TConstArrayView<UK2Node_Knot*> Knots)
{
	for (int32 Index = 1; Index < Knots.Num(); ++Index)
	{
		ECanCreateConnectionResponse Response = CONNECT_RESPONSE_DISALLOW;
		if (CanStageDirectConnection(
				Schema, *Knots[Index - 1]->GetOutputPin(), *Knots[Index]->GetInputPin(), EPinLinkReplacement::Keep, &Response
			))
		{
			continue;
		}
		return FString::Printf(
			TEXT("The K2 schema rejected staged internal knot connection %d (response %d); the original link was never replaced."),
			Index - 1,
			static_cast<int32>(Response)
		);
	}
	return {};
}

void LinkRouteChain(UEdGraphPin& OutputPin, UEdGraphPin& InputPin, const TConstArrayView<UK2Node_Knot*> Knots)
{
	OutputPin.BreakLinkTo(&InputPin, false);
	OutputPin.MakeLinkTo(Knots[0]->GetInputPin(), false);
	for (int32 Index = 1; Index < Knots.Num(); ++Index)
	{
		Knots[Index - 1]->GetOutputPin()->MakeLinkTo(Knots[Index]->GetInputPin(), false);
	}
	Knots.Last()->GetOutputPin()->MakeLinkTo(&InputPin, false);
}

// WHY: only the knots are notified, as in UEdGraphSchema_K2::OnPinConnectionDoubleCicked. Notifying the endpoints lets
// nodes such as Get Class Defaults rebuild their output pins and drop pins the author exposed by hand.
void ReconstructRouteKnots(const TConstArrayView<UK2Node_Knot*> Knots)
{
	for (UK2Node_Knot* Knot : Knots)
	{
		Knot->PostReconstructNode();
	}
}

[[nodiscard]]
bool IsInternalChainLinked(const TConstArrayView<UK2Node_Knot*> Knots)
{
	for (int32 Index = 1; Index < Knots.Num(); ++Index)
	{
		if (!HasExactMutualLink(*Knots[Index - 1]->GetOutputPin(), *Knots[Index]->GetInputPin())) { return false; }
	}
	return true;
}

[[nodiscard]]
const UEdGraphPin* ContinuationPin(const UK2Node_Knot& Knot, const EEdGraphPinDirection OriginDirection)
{ return OriginDirection == EGPD_Output ? Knot.GetOutputPin() : Knot.GetInputPin(); }

void AppendLogicalTerminals(
	const UEdGraphPin& From,
	const EEdGraphPinDirection OriginDirection,
	TSet<const UEdGraphNode*>& VisitedKnots,
	TArray<const UEdGraphPin*>& OutTerminals
)
{
	for (const UEdGraphPin* Linked : From.LinkedTo)
	{
		if (Linked == nullptr) { continue; }
		const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Linked->GetOwningNodeUnchecked());
		if (Knot == nullptr)
		{
			OutTerminals.Add(Linked);
			continue;
		}
		bool bAlreadyVisited = false;
		VisitedKnots.Add(Knot, &bAlreadyVisited);
		const UEdGraphPin* Next = ContinuationPin(*Knot, OriginDirection);
		if (!bAlreadyVisited && Next != nullptr)
		{
			AppendLogicalTerminals(*Next, OriginDirection, VisitedKnots, OutTerminals);
		}
	}
}

[[nodiscard]]
TArray<const UEdGraphPin*> LogicalTerminalsOf(const UEdGraphPin& Pin)
{
	TSet<const UEdGraphNode*> VisitedKnots;
	TArray<const UEdGraphPin*> Terminals;
	AppendLogicalTerminals(Pin, Pin.Direction, VisitedKnots, Terminals);
	return Terminals;
}

[[nodiscard]]
FLogicalPinId LogicalPinIdOf(const UEdGraphPin& Pin)
{ return FLogicalPinId{ Pin.GetOwningNodeUnchecked(), Pin.PinId }; }

[[nodiscard]]
FLogicalLink LogicalLinkBetween(const UEdGraphPin& Origin, const UEdGraphPin& Terminal)
{
	const FLogicalPinId OriginId = LogicalPinIdOf(Origin);
	const FLogicalPinId TerminalId = LogicalPinIdOf(Terminal);
	return Origin.Direction == EGPD_Output ? FLogicalLink{ OriginId, TerminalId } : FLogicalLink{ TerminalId, OriginId };
}

[[nodiscard]]
bool LogicalPinLess(const FLogicalPinId& Left, const FLogicalPinId& Right)
{
	if (Left.Node != Right.Node)
	{
		return reinterpret_cast<UPTRINT>(Left.Node) < reinterpret_cast<UPTRINT>(Right.Node);
	}
	return Left.PinId < Right.PinId;
}

[[nodiscard]]
bool LogicalLinkLess(const FLogicalLink& Left, const FLogicalLink& Right)
{
	if (LogicalPinLess(Left.Output, Right.Output)) { return true; }
	if (LogicalPinLess(Right.Output, Left.Output)) { return false; }
	return LogicalPinLess(Left.Input, Right.Input);
}

[[nodiscard]]
TArray<FLogicalLink> SortedLogicalLinks(const TConstArrayView<FLogicalLink> Links)
{
	TArray<FLogicalLink> Sorted(Links.GetData(), Links.Num());
	Sorted.Sort([](const FLogicalLink& Left, const FLogicalLink& Right) { return LogicalLinkLess(Left, Right); });
	return Sorted;
}

struct FLivePinId
{
	TWeakObjectPtr<UEdGraphNode> Node;
	FGuid PinId;
};

struct FLogicalLinkSnapshot
{
	TArray<FLivePinId> Pins;
	TArray<FLogicalLink> Links;
};

[[nodiscard]]
FLogicalLinkSnapshot SnapshotRouteLinks(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin)
{
	const TArray<const UEdGraphPin*> Endpoints = { &OutputPin, &InputPin };
	TArray<const UEdGraphPin*> Pins = Endpoints;
	for (const UEdGraphPin* Endpoint : Endpoints)
	{
		for (const UEdGraphPin* Sibling : LogicalTerminalsOf(*Endpoint))
		{
			Pins.AddUnique(Sibling);
		}
	}
	FLogicalLinkSnapshot Snapshot;
	Snapshot.Links = FK2RerouteRouter::CollectLogicalLinks(Pins);
	for (const UEdGraphPin* Pin : Pins)
	{
		Snapshot.Pins.Add({ Pin->GetOwningNodeUnchecked(), Pin->PinId });
	}
	return Snapshot;
}

[[nodiscard]]
TOptional<FString> LogicalLinkFailure(const FLogicalLinkSnapshot& Before)
{
	TArray<const UEdGraphPin*> LivePins;
	LivePins.Reserve(Before.Pins.Num());
	for (const FLivePinId& Pin : Before.Pins)
	{
		const UEdGraphPin* LivePin = ResolveLivePin(Pin.Node, Pin.PinId);
		if (LivePin == nullptr) { return FString(TEXT("affected-pin-missing")); }
		LivePins.Add(LivePin);
	}
	const TArray<FLogicalLink> After = FK2RerouteRouter::CollectLogicalLinks(LivePins);
	if (FK2RerouteRouter::CompareLogicalLinks(Before.Links, After) == ELogicalLinkChange::Same) { return {}; }
	return FString::Printf(TEXT("logical-links-changed before=%d after=%d"), Before.Links.Num(), After.Num());
}

[[nodiscard]]
TOptional<FString> RouteVerificationFailure(
	const FPlannedReroute& Route, const TConstArrayView<UK2Node_Knot*> Knots, const int32 OriginalInputLinkCount
)
{
	const UEdGraphPin* OutputPin = ResolveLivePin(Route.OutputNode, Route.OutputPinId);
	const UEdGraphPin* InputPin = ResolveLivePin(Route.InputNode, Route.InputPinId);
	const bool bInternalChainInstalled = IsInternalChainLinked(Knots);
	const bool bInstalled = OutputPin != nullptr && InputPin != nullptr
						 && HasExactMutualLink(*OutputPin, *Knots[0]->GetInputPin()) && bInternalChainInstalled
						 && HasExactMutualLink(*Knots.Last()->GetOutputPin(), *InputPin)
						 && InputPin->LinkedTo.Num() == OriginalInputLinkCount
						 && !HasExactMutualLink(*OutputPin, *InputPin);
	if (bInstalled) { return {}; }
	return FString::Printf(
		TEXT("live-output=%d live-input=%d internal-chain=%d input-link-count=%d"),
		OutputPin != nullptr ? 1 : 0,
		InputPin != nullptr ? 1 : 0,
		bInternalChainInstalled ? 1 : 0,
		InputPin != nullptr ? InputPin->LinkedTo.Num() : INDEX_NONE
	);
}

[[nodiscard]]
FInstallOutcome DiscardRouteKnots(UEdGraph& Graph, TArray<UK2Node_Knot*>& Knots, FString Failure, const FPackageDirtyState& PackageState)
{
	RemoveFailedKnots(Graph, Knots);
	PackageState.RestoreAfterFailure();
	return RefusedInstall(MoveTemp(Failure));
}

[[nodiscard]]
TOptional<FString> InstalledRouteFailure(
	const FPlannedReroute& Route,
	const TConstArrayView<UK2Node_Knot*> Knots,
	const int32 OriginalInputLinkCount,
	const FLogicalLinkSnapshot& LinksBefore
)
{
	TOptional<FString> Failure = RouteVerificationFailure(Route, Knots, OriginalInputLinkCount);
	if (!Failure.IsSet()) { Failure = LogicalLinkFailure(LinksBefore); }
	return Failure;
}

[[nodiscard]]
ETopologyRestoration RestoreRouteLinks(
	UEdGraph& Graph, const FPlannedReroute& Route, TArray<UK2Node_Knot*>& Knots, const FLogicalLinkSnapshot& LinksBefore
)
{
	if (RestoreOriginalDirectLink(Graph, Route, Knots) == ETopologyRestoration::Failed)
	{
		return ETopologyRestoration::Failed;
	}
	return LogicalLinkFailure(LinksBefore).IsSet() ? ETopologyRestoration::Failed : ETopologyRestoration::Intact;
}

[[nodiscard]]
FInstallOutcome RecoverFailedRoute(
	UEdGraph& Graph,
	const FPlannedReroute& Route,
	TArray<UK2Node_Knot*>& Knots,
	const FString& VerificationFailure,
	const FLogicalLinkSnapshot& LinksBefore,
	const FPackageDirtyState& PackageState
)
{
	FInstallOutcome Outcome;
	Outcome.Topology = RestoreRouteLinks(Graph, Route, Knots, LinksBefore);
	if (Outcome.Topology == ETopologyRestoration::Failed)
	{
		Outcome.Failure = FString::Printf(
			TEXT("FATAL topology-safety failure: a K2 node reconstructed a route endpoint (%s) and the exact original direct link could not be restored."),
			*VerificationFailure
		);
		return Outcome;
	}
	Outcome.Failure = FString::Printf(
		TEXT("A K2 node reconstructed a route endpoint (%s); the exact original direct link was restored and verified."),
		*VerificationFailure
	);
	PackageState.RestoreAfterFailure();
	return Outcome;
}

[[nodiscard]]
TOptional<int32> CanonicalRouteOrdinal(const FString& OrdinalText)
{
	const TOptional<int32> Ordinal = ParseWholeNumber(OrdinalText);
	if (!Ordinal.IsSet() || Ordinal.GetValue() < 0 || LexToString(Ordinal.GetValue()) != OrdinalText) { return {}; }
	return Ordinal;
}

void TagGeneratedKnots(const TConstArrayView<UK2Node_Knot*> Knots, const FRerouteEdge& Edge)
{
	for (int32 Index = 0; Index < Knots.Num(); ++Index)
	{
		FMetaData& MetaData = Knots[Index]->GetOutermost()->GetMetaData();
		const FString CanonicalNodeGuid = Knots[Index]->NodeGuid.ToString(EGuidFormats::Digits);
		MetaData.SetValue(Knots[Index], GeneratedRerouteMetadataKey, *CanonicalNodeGuid);
		MetaData.SetValue(Knots[Index], TEXT("GraphFormatter.LogicalEdge"), *Edge.StableKey);
		MetaData.SetValue(Knots[Index], TEXT("GraphFormatter.RouteOrdinal"), *LexToString(Index));
	}
}

[[nodiscard]]
FInstallOutcome InstallRoute(
	UEdGraph& Graph,
	const UEdGraphSchema_K2& Schema,
	const FPlannedReroute& Route,
	const ESourceLinkReplacement SourceLinkReplacement,
	const EMergeInputs MergeInputs
)
{
	const FPackageDirtyState PackageState(Graph);
	UEdGraphPin* OutputPin = ResolveLivePin(Route.OutputNode, Route.OutputPinId);
	UEdGraphPin* InputPin = ResolveLivePin(Route.InputNode, Route.InputPinId);
	if (HasSnappedEndpoint(OutputPin, InputPin)) { return RefusedInstall(SnappedEndpointRefusal); }
	if (!IsRoutableDirectLink(OutputPin, InputPin, Route.Edge, MergeInputs))
	{
		return RefusedInstall(TEXT("The original exclusive-input, exact reciprocal direct link no longer exists."));
	}
	const int32 OriginalInputLinkCount = InputPin->LinkedTo.Num();
	const FEdGraphPinType RoutePinType =
		OutputPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Wildcard ? OutputPin->PinType : InputPin->PinType;
	TArray<UK2Node_Knot*> Knots;
	TOptional<FString> Failure = SpawnRouteKnots(Graph, Route, RoutePinType, Knots);
	if (!Failure.IsSet())
	{
		Failure = BoundaryStagingFailure(Schema, *OutputPin, *InputPin, Knots, SourceLinkReplacement);
	}
	if (!Failure.IsSet()) { Failure = InternalStagingFailure(Schema, Knots); }
	if (Failure.IsSet()) { return DiscardRouteKnots(Graph, Knots, MoveTemp(*Failure), PackageState); }

	const FLogicalLinkSnapshot LinksBefore = SnapshotRouteLinks(*OutputPin, *InputPin);
	LinkRouteChain(*OutputPin, *InputPin, Knots);
	ReconstructRouteKnots(Knots);
	const TOptional<FString> VerificationFailure = InstalledRouteFailure(Route, Knots, OriginalInputLinkCount, LinksBefore);
	if (VerificationFailure.IsSet())
	{
		return RecoverFailedRoute(Graph, Route, Knots, *VerificationFailure, LinksBefore, PackageState);
	}
	TagGeneratedKnots(Knots, Route.Edge);
	return InstalledOutcome(MoveTemp(Knots));
}

[[nodiscard]]
bool IsExclusiveDirectLink(const UEdGraphPin* OutputPin, const UEdGraphPin* InputPin)
{
	return OutputPin != nullptr && InputPin != nullptr && InputPin->LinkedTo.Num() == 1
		&& HasExactMutualLink(*OutputPin, *InputPin);
}

[[nodiscard]]
bool IsTapLinked(const FPlannedReroute& Tap, const UK2Node_Knot& Knot)
{
	const UEdGraphPin* OutputPin = ResolveLivePin(Tap.OutputNode, Tap.OutputPinId);
	const UEdGraphPin* InputPin = ResolveLivePin(Tap.InputNode, Tap.InputPinId);
	return OutputPin != nullptr && InputPin != nullptr && InputPin->LinkedTo.Num() == 1
		&& HasExactMutualLink(*Knot.GetOutputPin(), *InputPin) && !HasExactMutualLink(*OutputPin, *InputPin);
}

[[nodiscard]]
FInstallOutcome RecoverFailedTap(const FPlannedReroute& Tap, UK2Node_Knot& Knot)
{
	if (UEdGraphPin* InputPin = ResolveLivePin(Tap.InputNode, Tap.InputPinId))
	{
		Knot.GetOutputPin()->BreakLinkTo(InputPin, false);
	}
	TArray<UK2Node_Knot*> NoKnots;
	FInstallOutcome Outcome;
	Outcome.Topology = RestoreOriginalDirectLink(*Knot.GetGraph(), Tap, NoKnots);
	Outcome.Failure =
		Outcome.Topology == ETopologyRestoration::Intact
			? TEXT("A K2 node reconstructed a shared-lane endpoint; the exact original direct link was restored.")
			: TEXT("FATAL topology-safety failure: a shared-lane endpoint was reconstructed and the original direct link could not be restored.");
	return Outcome;
}

void TagTapKnot(UK2Node_Knot& Knot, const FRerouteEdge& Edge)
{
	FMetaData& MetaData = Knot.GetOutermost()->GetMetaData();
	TArray<FString> Keys = FK2RerouteRouter::GetGeneratedTapKeys(&Knot);
	Keys.Add(Edge.StableKey);
	MetaData.SetValue(&Knot, GeneratedTapsMetadataKey, *FString::Join(Keys, TEXT("\n")));
}

[[nodiscard]]
FInstallOutcome InstallTap(const UEdGraphSchema_K2& Schema, const FPlannedReroute& Tap, UK2Node_Knot& Knot)
{
	UEdGraphPin* OutputPin = ResolveLivePin(Tap.OutputNode, Tap.OutputPinId);
	UEdGraphPin* InputPin = ResolveLivePin(Tap.InputNode, Tap.InputPinId);
	UEdGraphPin* KnotOutput = Knot.GetOutputPin();
	if (HasSnappedEndpoint(OutputPin, InputPin)) { return RefusedInstall(SnappedEndpointRefusal); }
	if (KnotOutput == nullptr || !IsExclusiveDirectLink(OutputPin, InputPin))
	{
		return RefusedInstall(TEXT("The original exclusive-input, exact reciprocal direct link no longer exists."));
	}
	ECanCreateConnectionResponse Response = CONNECT_RESPONSE_DISALLOW;
	if (!CanStageDirectConnection(Schema, *KnotOutput, *InputPin, EPinLinkReplacement::MayReplace, &Response))
	{
		return RefusedInstall(
			FString::Printf(
				TEXT("The K2 schema rejected the shared-lane connection (response %d); the original link was kept."),
				static_cast<int32>(Response)
			)
		);
	}
	OutputPin->BreakLinkTo(InputPin, false);
	KnotOutput->MakeLinkTo(InputPin, false);
	if (!IsTapLinked(Tap, Knot)) { return RecoverFailedTap(Tap, Knot); }
	TagTapKnot(Knot, Tap.Edge);
	return InstalledOutcome({});
}

[[nodiscard]]
FInstallOutcome InstallPlannedTap(
	const UEdGraphSchema_K2& Schema, const FPlannedReroute& Tap, const TMap<FString, TArray<UK2Node_Knot*>>& InstalledKnots
)
{
	const TArray<UK2Node_Knot*>* Trunk = InstalledKnots.Find(Tap.TapOfKey);
	if (Trunk == nullptr || !Trunk->IsValidIndex(Tap.TapKnotIndex))
	{
		return RefusedInstall(TEXT("The shared lane this wire taps was not installed; the direct link was kept."));
	}
	return InstallTap(Schema, Tap, *(*Trunk)[Tap.TapKnotIndex]);
}
} // namespace

TArray<FVector2D> FK2RerouteRouter::BuildRenderedPolyline(
	const TConstArrayView<FVector2D> LogicalPoints, const FWireEndTangents Tangents
)
{ return FlattenRenderedPolyline(LogicalPoints, Tangents, UnrealDefaultSplineTangents); }

TArray<FVector2D> FK2RerouteRouter::BuildCheckPolyline(
	const TConstArrayView<FVector2D> LogicalPoints, const EWireCheckShape Shape, const FWireEndTangents Tangents
)
{ return MakeCheckPolyline(LogicalPoints, Shape, Tangents); }

ESegmentBoxContact FK2RerouteRouter::SegmentTouchesClosedBox(const FVector2D& Start, const FVector2D& End, const FBox2D& Box)
{ return SegmentIntersectsBox(Start, End, Box) ? ESegmentBoxContact::Touches : ESegmentBoxContact::Apart; }

EBoxOverlap FK2RerouteRouter::KnotBoxesOverlap(const FBox2D& First, const FBox2D& Second)
{ return BoxesOverlapWithPositiveArea(First, Second) ? EBoxOverlap::PositiveArea : EBoxOverlap::None; }

double FK2RerouteRouter::Cross(const FVector2D& Left, const FVector2D& Right) { return Cross2D(Left, Right); }

EBroadPhase FK2RerouteRouter::SegmentsBroadPhase(
	const FVector2D& FirstStart, const FVector2D& FirstEnd, const FVector2D& SecondStart, const FVector2D& SecondEnd, const double Margin
)
{
	return SegmentsApart(FirstStart, FirstEnd, SecondStart, SecondEnd, Margin) ? EBroadPhase::Apart : EBroadPhase::MayMeet;
}

EBroadPhase FK2RerouteRouter::SegmentBoxBroadPhase(
	const FVector2D& Start, const FVector2D& End, const FBox2D& Box, const double Margin
)
{ return SegmentApartFromBox(Start, End, Box, Margin) ? EBroadPhase::Apart : EBroadPhase::MayMeet; }

TArray<FLogicalLink> FK2RerouteRouter::CollectLogicalLinks(const TConstArrayView<const UEdGraphPin*> Pins)
{
	TArray<FLogicalLink> Links;
	for (const UEdGraphPin* Pin : Pins)
	{
		if (Pin == nullptr) { continue; }
		for (const UEdGraphPin* Terminal : LogicalTerminalsOf(*Pin))
		{
			Links.Add(LogicalLinkBetween(*Pin, *Terminal));
		}
	}
	return Links;
}

ELogicalLinkChange FK2RerouteRouter::CompareLogicalLinks(
	const TConstArrayView<FLogicalLink> Before, const TConstArrayView<FLogicalLink> After
)
{
	return Before.Num() == After.Num() && SortedLogicalLinks(Before) == SortedLogicalLinks(After)
			 ? ELogicalLinkChange::Same
			 : ELogicalLinkChange::Changed;
}

bool FK2RerouteRouter::RenderedPolylinesIntersect(
	const TConstArrayView<FVector2D> FirstPolyline, const TConstArrayView<FVector2D> SecondPolyline
)
{
	return RenderedPolylinesIntersectExceptAtSharedTerminals(FirstPolyline, SecondPolyline, TConstArrayView<FVector2D>());
}

bool FK2RerouteRouter::RenderedPolylinesIntersectExceptAtSharedTerminals(
	const TConstArrayView<FVector2D> FirstPolyline,
	const TConstArrayView<FVector2D> SecondPolyline,
	const TConstArrayView<FVector2D> IgnoredSharedTerminals
)
{
	for (int32 FirstIndex = 1; FirstIndex < FirstPolyline.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = 1; SecondIndex < SecondPolyline.Num(); ++SecondIndex)
		{
			const FSegmentInteraction Interaction = GetSegmentInteraction(
				FirstPolyline[FirstIndex - 1],
				FirstPolyline[FirstIndex],
				SecondPolyline[SecondIndex - 1],
				SecondPolyline[SecondIndex]
			);
			if (!Interaction.bIntersects) { continue; }

			bool bIgnoredSharedTerminal = false;
			if (!Interaction.bCollinear && IsTerminalAdjacentSegment(Interaction.Intersection, FirstPolyline, FirstIndex)
				&& IsTerminalAdjacentSegment(Interaction.Intersection, SecondPolyline, SecondIndex))
			{
				for (const FVector2D& IgnoredTerminal : IgnoredSharedTerminals)
				{
					if (Interaction.Intersection.Equals(IgnoredTerminal))
					{
						bIgnoredSharedTerminal = true;
						break;
					}
				}
			}
			if (!bIgnoredSharedTerminal) { return true; }
		}
	}
	return false;
}

bool FK2RerouteRouter::IsGeneratedRerouteNode(const UEdGraphNode* Node)
{
	if (!Node || !Node->IsA<UK2Node_Knot>() || !Node->NodeGuid.IsValid()) { return false; }
	FMetaData& MetaData = Node->GetOutermost()->GetMetaData();
	return MetaData.HasValue(Node, GeneratedRerouteMetadataKey)
		&& MetaData.GetValue(Node, GeneratedRerouteMetadataKey) == Node->NodeGuid.ToString(EGuidFormats::Digits);
}

TOptional<FString> FK2RerouteRouter::GeneratedRouteKeyOf(const UEdGraphNode* Node)
{
	if (!IsGeneratedRerouteNode(Node)) { return {}; }
	FMetaData& MetaData = Node->GetOutermost()->GetMetaData();
	if (!MetaData.HasValue(Node, TEXT("GraphFormatter.LogicalEdge"))) { return {}; }
	FString LogicalEdgeKey = MetaData.GetValue(Node, TEXT("GraphFormatter.LogicalEdge"));
	if (LogicalEdgeKey.IsEmpty()) { return {}; }
	return LogicalEdgeKey;
}

TArray<FString> FK2RerouteRouter::GetGeneratedTapKeys(const UEdGraphNode* Node)
{
	TArray<FString> Keys;
	if (!IsGeneratedRerouteNode(Node)) { return Keys; }
	FMetaData& MetaData = Node->GetOutermost()->GetMetaData();
	if (!MetaData.HasValue(Node, GeneratedTapsMetadataKey)) { return Keys; }
	MetaData.GetValue(Node, GeneratedTapsMetadataKey).ParseIntoArray(Keys, TEXT("\n"));
	return Keys;
}

TOptional<FK2RerouteRouter::FGeneratedRoute> FK2RerouteRouter::FindGeneratedRoute(UEdGraph& Graph, const FStringView LogicalEdgeKey)
{
	struct FOrdinalKnot
	{
		UK2Node_Knot* Knot = nullptr;
		int32 Ordinal = INDEX_NONE;
	};

	TArray<FOrdinalKnot> OrderedKnots;
	const FString ExpectedKey(LogicalEdgeKey);
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UK2Node_Knot* Knot = Cast<UK2Node_Knot>(NodePointer.Get());
		if (!IsGeneratedRerouteNode(Knot)) { continue; }
		FMetaData& MetaData = Knot->GetOutermost()->GetMetaData();
		if (MetaData.GetValue(Knot, TEXT("GraphFormatter.LogicalEdge")) != ExpectedKey) { continue; }
		if (!MetaData.HasValue(Knot, TEXT("GraphFormatter.RouteOrdinal"))) { return {}; }
		const TOptional<int32> Ordinal =
			CanonicalRouteOrdinal(MetaData.GetValue(Knot, TEXT("GraphFormatter.RouteOrdinal")));
		if (!Ordinal.IsSet()) { return {}; }
		OrderedKnots.Add({ Knot, Ordinal.GetValue() });
	}
	OrderedKnots.Sort(
		[](const FOrdinalKnot& Left, const FOrdinalKnot& Right)
		{
			if (Left.Ordinal != Right.Ordinal) { return Left.Ordinal < Right.Ordinal; }
			return Left.Knot->NodeGuid < Right.Knot->NodeGuid;
		}
	);
	FGeneratedRoute Route;
	for (int32 Index = 0; Index < OrderedKnots.Num(); ++Index)
	{
		if (OrderedKnots[Index].Ordinal != Index) { return {}; }
		Route.Knots.Add(OrderedKnots[Index].Knot);
		Route.Waypoints.Add(FVector2D(
			OrderedKnots[Index].Knot->NodePosX + RerouteKnotWidth * 0.5,
			OrderedKnots[Index].Knot->NodePosY + RerouteKnotHeight * 0.5
		));
	}
	if (Route.Waypoints.IsEmpty()) { return {}; }
	return Route;
}

namespace
{
[[nodiscard]]
bool RerouteEdgeLess(const FRerouteEdge& Left, const FRerouteEdge& Right)
{
	if (Left.bExistingGeneratedRoute != Right.bExistingGeneratedRoute)
	{
		return Left.bExistingGeneratedRoute && !Right.bExistingGeneratedRoute;
	}
	if (Left.bExecution != Right.bExecution) { return Left.bExecution && !Right.bExecution; }
	return Left.StableKey < Right.StableKey;
}

[[nodiscard]]
TArray<FRerouteEdge> SortedRerouteEdges(const TConstArrayView<FRerouteEdge> Edges)
{
	TArray<FRerouteEdge> SortedEdges(Edges.GetData(), Edges.Num());
	SortedEdges.Sort([](const FRerouteEdge& Left, const FRerouteEdge& Right) { return RerouteEdgeLess(Left, Right); });
	return SortedEdges;
}

struct FEdgeEnds
{
	UEdGraphNode* OutputNode = nullptr;
	UEdGraphNode* InputNode = nullptr;

	[[nodiscard]]
	bool AreInScope(const TSet<UEdGraphNode*>& Scope) const
	{ return OutputNode != nullptr && InputNode != nullptr && Scope.Contains(OutputNode) && Scope.Contains(InputNode); }

	[[nodiscard]]
	bool TouchesGeneratedReroute() const
	{
		return FK2RerouteRouter::IsGeneratedRerouteNode(OutputNode) || FK2RerouteRouter::IsGeneratedRerouteNode(InputNode);
	}
};

[[nodiscard]]
FEdgeEnds EdgeEndsOf(const FRerouteEdge& Edge)
{
	return FEdgeEnds{ Edge.OutputPin ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr,
					  Edge.InputPin ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr };
}

[[nodiscard]]
int32 PerEdgePlanningBudget(const TArray<FRerouteEdge>& SortedEdges, const TSet<UEdGraphNode*>& Scope, const int32 PlanningWorkBudget)
{
	int32 PlanningSlotCount = 0;
	for (const FRerouteEdge& Edge : SortedEdges)
	{
		if (!Edge.bReservationOnly && EdgeEndsOf(Edge).AreInScope(Scope)) { ++PlanningSlotCount; }
	}
	return FMath::Max(1, PlanningWorkBudget / FMath::Max(1, PlanningSlotCount));
}

[[nodiscard]]
TArray<FRerouteObstacle> DirectObstaclesOf(const TConstArrayView<FRerouteObstacle> Obstacles)
{
	TArray<FRerouteObstacle> DirectObstacles;
	DirectObstacles.Reserve(Obstacles.Num());
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (!FK2RerouteRouter::IsGeneratedRerouteNode(Obstacle.Node)) { DirectObstacles.Add(Obstacle); }
	}
	return DirectObstacles;
}

[[nodiscard]]
TArray<FReservedRoute> InitialReservations(const TArray<FRerouteEdge>& SortedEdges, const EWireCheckShape Shape)
{
	TArray<FReservedRoute> ReservedRoutes;
	ReservedRoutes.Reserve(SortedEdges.Num() * 2);
	for (const FRerouteEdge& Edge : SortedEdges)
	{
		if (Edge.bExistingGeneratedRoute)
		{
			if (!Edge.PreferredWaypoints.IsEmpty())
			{
				ReservedRoutes.Add(MakeReservation(Edge, Edge.PreferredWaypoints, Shape));
			}
		}
		else if (Edge.OutputPin != nullptr && Edge.InputPin != nullptr)
		{
			ReservedRoutes.Add(MakeReservation(Edge, TConstArrayView<FVector2D>(), Shape));
		}
	}
	return ReservedRoutes;
}

class FReroutePlanner
{
public:
	FReroutePlanner(
		const TArray<FRerouteEdge>& SortedEdges,
		const TConstArrayView<FRerouteObstacle> InObstacles,
		const TSet<UEdGraphNode*>& InScope,
		const FRerouteSettings& InSettings,
		const double InGridSize
	)
		: Obstacles(InObstacles)
		, Scope(InScope)
		, Settings(InSettings)
		, GridSize(InGridSize)
		, PerEdgeBudget(PerEdgePlanningBudget(SortedEdges, InScope, InSettings.PlanningWorkBudget))
		, DirectObstacles(DirectObstaclesOf(InObstacles))
		, ReservedRoutes(InitialReservations(SortedEdges, InSettings.WireCheckShape))
	{
		Result.bReplaceExclusiveSourceLink = Settings.bReplaceExclusiveSourceLink;
		Result.bAllowMergeInputs = Settings.bAllowMergeInputs;
	}

	void PlanEdge(const FRerouteEdge& Edge)
	{
		if (Edge.bExistingGeneratedRoute)
		{
			ReportIncompleteGeneratedRoute(Edge);
			return;
		}
		if (Edge.bReservationOnly) { return; }
		const FEdgeEnds Ends = EdgeEndsOf(Edge);
		if (!Ends.AreInScope(Scope))
		{
			++Result.SkippedWires;
			return;
		}
		if (Ends.TouchesGeneratedReroute()) { return; }
		ReservedRoutes.RemoveAll([&Edge](const FReservedRoute& Reserved) { return Reserved.StableKey == Edge.StableKey; });
		SearchAndRecord(Edge, Ends);
	}

	[[nodiscard]]
	FReroutePlan TakeResult()
	{ return MoveTemp(Result); }

private:
	void ReportIncompleteGeneratedRoute(const FRerouteEdge& Edge)
	{
		if (!Edge.PreferredWaypoints.IsEmpty()) { return; }
		++Result.SkippedWires;
		Result.Diagnostics.Add(FString::Printf(TEXT("%s: Existing generated route metadata is incomplete."), *Edge.StableKey));
	}

	void SearchAndRecord(const FRerouteEdge& Edge, const FEdgeEnds& Ends)
	{
		const FRouteSearchInputs SearchInputs{ Edge, Obstacles, DirectObstacles, ReservedRoutes, Settings, GridSize };
		FRouteSearchRun Search = SearchRoute(SearchInputs, PerEdgeBudget, Result.Diagnostics);
		if (Search.Result.Requirement == ERouteRequirement::Required) { Result.RequiredRouteKeys.Add(Edge.StableKey); }
		if (Search.Budget.bExhausted)
		{
			RecordExhaustedBudget(Edge);
			return;
		}
		if (Search.Result.Waypoints.IsEmpty())
		{
			RecordUnroutedEdge(Edge, Search.Result);
			return;
		}
		AddPlannedRoute(Edge, Ends, MoveTemp(Search.Result.Waypoints));
	}

	void RecordExhaustedBudget(const FRerouteEdge& Edge)
	{
		ReservedRoutes.Add(MakeReservation(Edge, TConstArrayView<FVector2D>(), Settings.WireCheckShape));
		Result.bPlanningBudgetExhausted = true;
		++Result.SkippedWires;
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("%s: The deterministic per-wire routing work budget was exhausted; this wire was left unchanged."),
				*Edge.StableKey
			)
		);
	}

	void RecordUnroutedEdge(const FRerouteEdge& Edge, const FRouteSearchResult& Search)
	{
		if (Search.Requirement == ERouteRequirement::Required)
		{
			++Result.SkippedWires;
			Result.Diagnostics.Add(FString::Printf(TEXT("%s: %s"), *Edge.StableKey, *Search.Failure));
		}
		ReservedRoutes.Add(MakeReservation(Edge, TConstArrayView<FVector2D>(), Settings.WireCheckShape));
	}

	void AddPlannedRoute(const FRerouteEdge& Edge, const FEdgeEnds& Ends, TArray<FVector2D>&& Waypoints)
	{
		FPlannedReroute& PlannedRoute = Result.Routes.AddDefaulted_GetRef();
		PlannedRoute.Edge = Edge;
		PlannedRoute.Waypoints = MoveTemp(Waypoints);
		PlannedRoute.OutputNode = Ends.OutputNode;
		PlannedRoute.InputNode = Ends.InputNode;
		PlannedRoute.OutputPinId = Edge.OutputPin->PinId;
		PlannedRoute.InputPinId = Edge.InputPin->PinId;
		ReservedRoutes.Add(MakeReservation(Edge, PlannedRoute.Waypoints, Settings.WireCheckShape));
	}

	TConstArrayView<FRerouteObstacle> Obstacles;
	const TSet<UEdGraphNode*>& Scope;
	const FRerouteSettings& Settings;
	double GridSize = 0.0;
	int32 PerEdgeBudget = 1;
	TArray<FRerouteObstacle> DirectObstacles;
	TArray<FReservedRoute> ReservedRoutes;
	FReroutePlan Result;
};
} // namespace

FReroutePlan FK2RerouteRouter::Plan(
	TConstArrayView<FRerouteEdge> Edges,
	TConstArrayView<FRerouteObstacle> Obstacles,
	const TSet<UEdGraphNode*>& Scope,
	const FRerouteSettings& Settings,
	const double GridSize
)
{
	const TArray<FRerouteEdge> SortedEdges = SortedRerouteEdges(Edges);
	FReroutePlanner Planner(SortedEdges, Obstacles, Scope, Settings, GridSize);
	for (const FRerouteEdge& Edge : SortedEdges)
	{
		Planner.PlanEdge(Edge);
	}
	return Planner.TakeResult();
}

#if WITH_DEV_AUTOMATION_TESTS
namespace
{
TAutoConsoleVariable<int32> CVarInjectRestorationFailureAfterRoutes(
	TEXT("GraphFormatter.Test.InjectRerouteRestorationFailureAfterRoutes"),
	-1,
	TEXT("Test only: report a fatal reroute restoration failure after this many installed routes (-1 = off).")
);

[[nodiscard]]
bool ShouldInjectRestorationFailure(const FRerouteResult& Result)
{
	const int32 After = CVarInjectRestorationFailureAfterRoutes.GetValueOnGameThread();
	return After >= 0 && Result.RoutedWires >= After;
}
} // namespace
#endif

FRerouteResult FK2RerouteRouter::ApplyPlan(UEdGraph& Graph, const FReroutePlan& Plan)
{
	FRerouteResult Result;
	Result.SkippedWires = Plan.SkippedWires;
	Result.bPlanningBudgetExhausted = Plan.bPlanningBudgetExhausted;
	Result.Diagnostics = Plan.Diagnostics;
	const UEdGraphSchema_K2* Schema = Cast<UEdGraphSchema_K2>(Graph.GetSchema());
	if (!Schema)
	{
		Result.SkippedWires += Plan.Routes.Num();
		Result.Diagnostics.Add(TEXT("Reroute generation is available only for K2 graphs."));
		return Result;
	}

	TMap<FString, TArray<UK2Node_Knot*>> InstalledKnots;
	for (const FPlannedReroute& PlannedRoute : Plan.Routes)
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (ShouldInjectRestorationFailure(Result)) { break; }
#endif
		const bool bTap = !PlannedRoute.TapOfKey.IsEmpty();
		FInstallOutcome Outcome = bTap ? InstallPlannedTap(*Schema, PlannedRoute, InstalledKnots)
									   : InstallRoute(
											 Graph,
											 *Schema,
											 PlannedRoute,
											 Plan.bReplaceExclusiveSourceLink ? ESourceLinkReplacement::ReplaceExclusive
																			  : ESourceLinkReplacement::Keep,
											 Plan.bAllowMergeInputs ? EMergeInputs::Allow : EMergeInputs::Forbid
										 );
		if (Outcome.Install == EInstall::Installed)
		{
			++Result.RoutedWires;
			Result.CreatedKnots += Outcome.Knots.Num();
			if (!bTap) { InstalledKnots.Add(PlannedRoute.Edge.StableKey, MoveTemp(Outcome.Knots)); }
			continue;
		}

		++Result.SkippedWires;
		Result.bTopologyRestorationFailed |= Outcome.Topology == ETopologyRestoration::Failed;
		Result.Diagnostics.Add(FString::Printf(TEXT("%s: %s"), *PlannedRoute.Edge.StableKey, *Outcome.Failure));
		if (Outcome.Topology == ETopologyRestoration::Failed) { break; }
	}
#if WITH_DEV_AUTOMATION_TESTS
	if (!Result.bTopologyRestorationFailed && ShouldInjectRestorationFailure(Result))
	{
		Result.bTopologyRestorationFailed = true;
		Result.Diagnostics.Add(TEXT("Injected fatal reroute restoration failure (test only)."));
	}
#endif
	return Result;
}

FRerouteResult FK2RerouteRouter::Route(
	UEdGraph& Graph,
	TConstArrayView<FRerouteEdge> Edges,
	TConstArrayView<FRerouteObstacle> Obstacles,
	const TSet<UEdGraphNode*>& Scope,
	const FRerouteSettings& Settings,
	const double GridSize
)
{ return ApplyPlan(Graph, Plan(Edges, Obstacles, Scope, Settings, GridSize)); }
} // namespace GraphFormatter::K2
