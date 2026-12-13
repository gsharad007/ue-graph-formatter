/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2Geometry.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "K2/K2GraphFormatter.h"
#include "K2/K2LayoutCore.h"
#include "Math/RandomStream.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"

namespace GraphFormatter::K2::GeometryTests
{
namespace
{
constexpr double CoordinateSlack = 1.0e-6;
constexpr int32 PropertySeed = 20261212;
constexpr int32 RandomCaseCount = 2000;
constexpr int32 ReportedFailureLimit = 8;
constexpr double FieldMinimum = -100.0;
constexpr double FieldMaximum = 300.0;
constexpr double BoxCornerMaximum = 100.0;
constexpr double BoxMinimumSize = 4.0;
constexpr double BoxMaximumSize = 200.0;
constexpr int32 PolylineMaximumPoints = 6;
constexpr double SampleSpacing = 0.05;
constexpr double HalfSpacing = 0.5;
constexpr double DeepInteriorSlack = 1.0e-3;
constexpr double DeepInteriorDepth = 2.0 * BoxInteriorMargin + DeepInteriorSlack;
constexpr int32 MaximumCells = 1024;
constexpr int32 MaximumGraphUnits = 10000;

const FBox2D UnitTestBox(FVector2D(0.0, 0.0), FVector2D(10.0, 10.0));

struct FPropertyLog
{
	int32 Checked = 0;
	int32 Mismatches = 0;
	TArray<FString> FirstFailures;

	void Fail(const FString& Failure)
	{
		++Mismatches;
		if (FirstFailures.Num() < ReportedFailureLimit) { FirstFailures.Add(Failure); }
	}
};

void ReportPropertyLog(FAutomationTestBase& Test, const FPropertyLog& Log, const TCHAR* What)
{
	for (const FString& Failure : Log.FirstFailures)
	{
		Test.AddError(FString::Printf(TEXT("seed %d, %s"), PropertySeed, *Failure));
	}
	Test.TestEqual(*FString::Printf(TEXT("%s (of %d)"), What, Log.Checked), Log.Mismatches, 0);
}

[[nodiscard]]
FString DescribePoint(const FVector2D Point)
{ return FString::Printf(TEXT("(%.17g, %.17g)"), Point.X, Point.Y); }

[[nodiscard]]
FString DescribeBox(const FBox2D& Box)
{ return FString::Printf(TEXT("[%s - %s]"), *DescribePoint(Box.Min), *DescribePoint(Box.Max)); }

[[nodiscard]]
FString DescribeSegment(const FVector2D Start, const FVector2D End, const FBox2D& Box)
{ return FString::Printf(TEXT("segment %s-%s box %s"), *DescribePoint(Start), *DescribePoint(End), *DescribeBox(Box)); }

[[nodiscard]]
FString DescribeClip(const TOptional<FVector2D>& Clipped)
{ return Clipped.IsSet() ? DescribePoint(Clipped.GetValue()) : FString(TEXT("unset")); }

[[nodiscard]]
FVector2D RandomPoint(FRandomStream& Stream)
{ return FVector2D(Stream.FRandRange(FieldMinimum, FieldMaximum), Stream.FRandRange(FieldMinimum, FieldMaximum)); }

[[nodiscard]]
FBox2D RandomBox(FRandomStream& Stream)
{
	const FVector2D Min(Stream.FRandRange(0.0, BoxCornerMaximum), Stream.FRandRange(0.0, BoxCornerMaximum));
	const FVector2D Size(
		Stream.FRandRange(BoxMinimumSize, BoxMaximumSize), Stream.FRandRange(BoxMinimumSize, BoxMaximumSize)
	);
	return FBox2D(Min, Min + Size);
}

[[nodiscard]]
double DistanceToBox(const FVector2D Point, const FBox2D& Box)
{ return FMath::Sqrt(Box.ComputeSquaredDistanceToPoint(Point)); }

[[nodiscard]]
double DepthInside(const FVector2D Point, const FBox2D& Box)
{
	return FMath::Min(
		FMath::Min(Point.X - Box.Min.X, Box.Max.X - Point.X), FMath::Min(Point.Y - Box.Min.Y, Box.Max.Y - Point.Y)
	);
}

[[nodiscard]]
double DistanceToSegment(const FVector2D Point, const FVector2D Start, const FVector2D End)
{ return FVector2D::Distance(Point, FMath::ClosestPointOnSegment2D(Point, Start, End)); }

void CheckClippedPoint(const FVector2D Start, const FVector2D End, const FBox2D& Box, FPropertyLog& Log)
{
	++Log.Checked;
	const TOptional<FVector2D> Clipped = ClippedSegmentMidpoint(Start, End, Box);
	if (!Clipped.IsSet()) { return; }
	const double OffSegment = DistanceToSegment(Clipped.GetValue(), Start, End);
	const double OutsideBox = DistanceToBox(Clipped.GetValue(), Box);
	if (OffSegment <= CoordinateSlack && OutsideBox <= CoordinateSlack) { return; }
	Log.Fail(
		FString::Printf(
			TEXT("%s: clipped %s is %.3g off the segment and %.3g outside the box"),
			*DescribeSegment(Start, End, Box),
			*DescribeClip(Clipped),
			OffSegment,
			OutsideBox
		)
	);
}

[[nodiscard]]
double BoundaryDistance(const FVector2D Point, const FBox2D& Box)
{ return FMath::Max(DistanceToBox(Point, Box), FMath::Abs(DepthInside(Point, Box))); }

void CheckClipSymmetry(const FVector2D Start, const FVector2D End, const FBox2D& Box, FPropertyLog& Log)
{
	++Log.Checked;
	const TOptional<FVector2D> Forward = ClippedSegmentMidpoint(Start, End, Box);
	const TOptional<FVector2D> Backward = ClippedSegmentMidpoint(End, Start, Box);
	if (!Forward.IsSet() && !Backward.IsSet()) { return; }
	if (Forward.IsSet() && Backward.IsSet() && Forward->Equals(Backward.GetValue(), CoordinateSlack)) { return; }
	const TOptional<FVector2D>& Lone = Forward.IsSet() ? Forward : Backward;
	const bool bGrazing = Forward.IsSet() != Backward.IsSet() && BoundaryDistance(Lone.GetValue(), Box) <= CoordinateSlack;
	if (bGrazing) { return; }
	Log.Fail(
		FString::Printf(
			TEXT("%s: forward %s, backward %s"), *DescribeSegment(Start, End, Box), *DescribeClip(Forward), *DescribeClip(Backward)
		)
	);
}

enum class EOracleVerdict : uint8
{
	Clear,
	Deep,
	Unsure,
};

struct FSampledSegment
{
	double MaximumDepth = TNumericLimits<double>::Lowest();
	double MinimumOutsideDistance = TNumericLimits<double>::Max();
	double Spacing = 0.0;
};

[[nodiscard]]
FSampledSegment SampleSegment(const FVector2D Start, const FVector2D End, const FBox2D& Box)
{
	FSampledSegment Sampled;
	const double Length = FVector2D::Distance(Start, End);
	const int32 Intervals = FMath::Max(1, FMath::CeilToInt32(Length / SampleSpacing));
	Sampled.Spacing = Length / static_cast<double>(Intervals);
	for (int32 Index = 0; Index <= Intervals; ++Index)
	{
		const FVector2D Point = FMath::Lerp(Start, End, static_cast<double>(Index) / static_cast<double>(Intervals));
		Sampled.MaximumDepth = FMath::Max(Sampled.MaximumDepth, DepthInside(Point, Box));
		Sampled.MinimumOutsideDistance = FMath::Min(Sampled.MinimumOutsideDistance, DistanceToBox(Point, Box));
	}
	return Sampled;
}

// WHY: a segment reaching depth D has its clipped midpoint at depth >= D / 2, so depth above twice the margin must
// count as inside; samples at most Spacing apart that all stay Spacing / 2 outside prove the segment misses the box.
[[nodiscard]]
EOracleVerdict JudgeBySampling(const FSampledSegment& Sampled)
{
	if (Sampled.MaximumDepth > DeepInteriorDepth) { return EOracleVerdict::Deep; }
	if (Sampled.MinimumOutsideDistance > Sampled.Spacing * HalfSpacing) { return EOracleVerdict::Clear; }
	return EOracleVerdict::Unsure;
}

struct FOracleTally
{
	int32 Deep = 0;
	int32 Clear = 0;
	int32 Unsure = 0;
};

void CheckAgainstOracle(const FVector2D Start, const FVector2D End, const FBox2D& Box, FPropertyLog& Log, FOracleTally& Tally)
{
	++Log.Checked;
	const FSampledSegment Sampled = SampleSegment(Start, End, Box);
	const EOracleVerdict Verdict = JudgeBySampling(Sampled);
	const bool bEnters = SegmentIntersectsBoxInterior(Start, End, Box);
	Tally.Deep += Verdict == EOracleVerdict::Deep ? 1 : 0;
	Tally.Clear += Verdict == EOracleVerdict::Clear ? 1 : 0;
	Tally.Unsure += Verdict == EOracleVerdict::Unsure ? 1 : 0;
	const bool bAgrees = Verdict == EOracleVerdict::Unsure || bEnters == (Verdict == EOracleVerdict::Deep);
	if (bAgrees) { return; }
	Log.Fail(
		FString::Printf(
			TEXT("%s: production %s, oracle depth %.6g outside %.6g spacing %.3g"),
			*DescribeSegment(Start, End, Box),
			bEnters ? TEXT("enters") : TEXT("clear"),
			Sampled.MaximumDepth,
			Sampled.MinimumOutsideDistance,
			Sampled.Spacing
		)
	);
}

[[nodiscard]]
TArray<FVector2D> RandomPolyline(FRandomStream& Stream)
{
	TArray<FVector2D> Points;
	const int32 Count = Stream.RandRange(2, PolylineMaximumPoints);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		Points.Add(RandomPoint(Stream));
	}
	return Points;
}

[[nodiscard]]
FString DescribePolyline(const TConstArrayView<FVector2D> Points)
{
	TArray<FString> Parts;
	for (const FVector2D& Point : Points)
	{
		Parts.Add(DescribePoint(Point));
	}
	return FString::Join(Parts, TEXT(" "));
}

[[nodiscard]]
const TCHAR* DescribeContact(const EPolylineBoxContact Contact)
{ return Contact == EPolylineBoxContact::EntersInterior ? TEXT("enters") : TEXT("clear"); }

struct FLaneRowsCase
{
	int32 Cells = 0;
	int32 Cell = 0;
	int32 RowPitch = 0;
};

[[nodiscard]]
int32 ExpectedLaneRows(const int32 Cells, const int32 Cell, const int32 RowPitch)
{
	const int64 Quotient = static_cast<int64>(Cells) * static_cast<int64>(Cell) / static_cast<int64>(RowPitch);
	return FMath::Max(1, static_cast<int32>(Quotient));
}

void CheckLaneRows(const int32 Cells, const int32 Cell, const int32 RowPitch, FPropertyLog& Log)
{
	++Log.Checked;
	const int32 Expected = ExpectedLaneRows(Cells, Cell, RowPitch);
	const int32 Actual = LaneRowsForCells(Cells, static_cast<double>(Cell), static_cast<double>(RowPitch));
	if (Expected == Actual) { return; }
	Log.Fail(
		FString::Printf(TEXT("cells %d cell %d row pitch %d: expected %d, got %d"), Cells, Cell, RowPitch, Expected, Actual)
	);
}

[[nodiscard]]
K2Layout::FNodeSnapshot SnapshotNode(const TCHAR* Key)
{
	K2Layout::FNodeSnapshot Node;
	Node.Key = K2Layout::FNodeKey(Key);
	Node.Size = FVector2D(200.0, 100.0);
	return Node;
}

[[nodiscard]]
K2Layout::FPlannedNodePosition PlannedNode(const TCHAR* Key, const FVector2D Position)
{
	K2Layout::FPlannedNodePosition Planned;
	Planned.Node = K2Layout::FNodeKey(Key);
	Planned.Position = Position;
	return Planned;
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryTwoCornersTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.SegmentThroughTwoCornersIsInside",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryTwoCornersTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const TOptional<FVector2D> Diagonal =
		ClippedSegmentMidpoint(FVector2D(-30.0, -30.0), FVector2D(20.0, 20.0), UnitTestBox);
	if (TestTrue(TEXT("a diagonal through two corners clips to the box"), Diagonal.IsSet()))
	{
		TestTrue(TEXT("its clipped midpoint is the box centre"), Diagonal->Equals(FVector2D(5.0, 5.0), CoordinateSlack));
	}
	TestFalse(
		TEXT("a segment left of the box misses it"),
		ClippedSegmentMidpoint(FVector2D(-30.0, 5.0), FVector2D(-20.0, 5.0), UnitTestBox).IsSet()
	);
	const TOptional<FVector2D> Corner = ClippedSegmentMidpoint(FVector2D(-10.0, -10.0), FVector2D(0.0, 0.0), UnitTestBox);
	if (TestTrue(TEXT("a segment ending on a corner touches the box"), Corner.IsSet()))
	{
		TestTrue(TEXT("it touches only that corner"), Corner->Equals(FVector2D(0.0, 0.0), CoordinateSlack));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryClipPropertyTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.ClippedPointOnSegmentAndInClosedBoxProperty",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryClipPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FPropertyLog Placement;
	FPropertyLog Symmetry;
	FRandomStream Stream(PropertySeed);
	for (int32 Case = 0; Case < RandomCaseCount; ++Case)
	{
		const FBox2D Box = RandomBox(Stream);
		const FVector2D Start = RandomPoint(Stream);
		const FVector2D End = RandomPoint(Stream);
		CheckClippedPoint(Start, End, Box, Placement);
		CheckClipSymmetry(Start, End, Box, Symmetry);
	}
	ReportPropertyLog(*this, Placement, TEXT("clipped points off the segment or outside the closed box"));
	ReportPropertyLog(*this, Symmetry, TEXT("segments whose clip changes when Start and End swap"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryZeroLengthTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.ZeroLengthSegment",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryZeroLengthTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FVector2D Inside(4.0, 6.0);
	const TOptional<FVector2D> Kept = ClippedSegmentMidpoint(Inside, Inside, UnitTestBox);
	if (TestTrue(TEXT("a point inside the box clips to itself"), Kept.IsSet()))
	{
		TestTrue(TEXT("the clipped point is the point"), Kept->Equals(Inside, CoordinateSlack));
	}
	TestTrue(
		TEXT("a point inside the box is inside its interior"), SegmentIntersectsBoxInterior(Inside, Inside, UnitTestBox)
	);
	const FVector2D Outside(14.0, 6.0);
	TestFalse(
		TEXT("a point outside the box clips to nothing"), ClippedSegmentMidpoint(Outside, Outside, UnitTestBox).IsSet()
	);
	TestFalse(
		TEXT("a point outside the box misses its interior"), SegmentIntersectsBoxInterior(Outside, Outside, UnitTestBox)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryAlongEdgeTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.SegmentAlongEdge",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryAlongEdgeTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FVector2D Start(2.0, 0.0);
	const FVector2D End(8.0, 0.0);
	const TOptional<FVector2D> Clipped = ClippedSegmentMidpoint(Start, End, UnitTestBox);
	if (TestTrue(TEXT("a segment on the top edge touches the closed box"), Clipped.IsSet()))
	{
		TestTrue(TEXT("its clipped midpoint is the segment midpoint"), Clipped->Equals(FVector2D(5.0, 0.0), CoordinateSlack));
	}
	TestFalse(
		TEXT("a segment on an edge does not enter the interior"), SegmentIntersectsBoxInterior(Start, End, UnitTestBox)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryInvertedBoxTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.InvertedBoxClipsToNothing",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryInvertedBoxTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FBox2D Inverted(FVector2D(10.0, 10.0), FVector2D(0.0, 0.0));
	const TOptional<FVector2D> Diagonal = ClippedSegmentMidpoint(FVector2D(-5.0, -5.0), FVector2D(15.0, 15.0), Inverted);
	TestFalse(*FString::Printf(TEXT("a diagonal clips to nothing (got %s)"), *DescribeClip(Diagonal)), Diagonal.IsSet());
	const TOptional<FVector2D> Across = ClippedSegmentMidpoint(FVector2D(-5.0, 5.0), FVector2D(15.0, 5.0), Inverted);
	TestFalse(
		*FString::Printf(TEXT("a horizontal segment clips to nothing (got %s)"), *DescribeClip(Across)), Across.IsSet()
	);
	const FVector2D Centre(5.0, 5.0);
	TestFalse(TEXT("a point between the corners clips to nothing"), ClippedSegmentMidpoint(Centre, Centre, Inverted).IsSet());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryOppositeCornersTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.OppositeCornerPassThroughEntersInterior",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryOppositeCornersTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FVector2D Start(-30.0, -30.0);
	const FVector2D End(20.0, 20.0);
	TestTrue(TEXT("a wire through both corners enters the box"), SegmentIntersectsBoxInterior(Start, End, UnitTestBox));
	const TArray<FVector2D> Polyline = { Start, End };
	TestTrue(
		TEXT("the polyline enters the box with the bounds check"),
		PolylineContactWithBoxInterior(Polyline, UnitTestBox, EBoundsPrefilter::Apply) == EPolylineBoxContact::EntersInterior
	);
	TestTrue(
		TEXT("the polyline enters the box without the bounds check"),
		PolylineContactWithBoxInterior(Polyline, UnitTestBox, EBoundsPrefilter::Skip) == EPolylineBoxContact::EntersInterior
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryCornerTouchTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.CornerTouchDoesNotEnterInterior",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryCornerTouchTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestFalse(
		TEXT("a wire ending on a corner stays out"),
		SegmentIntersectsBoxInterior(FVector2D(-10.0, -10.0), FVector2D(0.0, 0.0), UnitTestBox)
	);
	TestFalse(
		TEXT("a wire passing through one corner stays out"),
		SegmentIntersectsBoxInterior(FVector2D(-10.0, 10.0), FVector2D(10.0, -10.0), UnitTestBox)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryInteriorOracleTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.SegmentInteriorMatchesSamplingProperty",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryInteriorOracleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FPropertyLog Log;
	FOracleTally Tally;
	FRandomStream Stream(PropertySeed);
	for (int32 Case = 0; Case < RandomCaseCount; ++Case)
	{
		const FBox2D Box = RandomBox(Stream);
		const FVector2D Start = RandomPoint(Stream);
		const FVector2D End = RandomPoint(Stream);
		CheckAgainstOracle(Start, End, Box, Log, Tally);
	}
	AddInfo(FString::Printf(TEXT("oracle: %d deep, %d clear, %d near an edge"), Tally.Deep, Tally.Clear, Tally.Unsure));
	ReportPropertyLog(*this, Log, TEXT("segments where the interior test disagrees with dense sampling"));
	TestTrue(TEXT("some random segments pass deep inside a box"), Tally.Deep > 0);
	TestTrue(TEXT("some random segments miss their box"), Tally.Clear > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2GeometryPrefilterPropertyTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.PolylineBoundsPrefilterProperty",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2GeometryPrefilterPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FPropertyLog Log;
	int32 Entering = 0;
	int32 RejectedByBounds = 0;
	FRandomStream Stream(PropertySeed);
	for (int32 Case = 0; Case < RandomCaseCount; ++Case)
	{
		const FBox2D Box = RandomBox(Stream);
		const TArray<FVector2D> Points = RandomPolyline(Stream);
		++Log.Checked;
		const EPolylineBoxContact Filtered = PolylineContactWithBoxInterior(Points, Box, EBoundsPrefilter::Apply);
		const EPolylineBoxContact Unfiltered = PolylineContactWithBoxInterior(Points, Box, EBoundsPrefilter::Skip);
		const FBox2D Bounds = PolylineBounds(Points);
		Entering += Unfiltered == EPolylineBoxContact::EntersInterior ? 1 : 0;
		RejectedByBounds += SegmentMissesBoxRange(Bounds.Min, Bounds.Max, Box) ? 1 : 0;
		if (Filtered == Unfiltered) { continue; }
		Log.Fail(
			FString::Printf(
				TEXT("polyline %s box %s: with bounds check %s, without %s"),
				*DescribePolyline(Points),
				*DescribeBox(Box),
				DescribeContact(Filtered),
				DescribeContact(Unfiltered)
			)
		);
	}
	AddInfo(FString::Printf(TEXT("%d polylines enter their box, %d are rejected by bounds"), Entering, RejectedByBounds));
	ReportPropertyLog(*this, Log, TEXT("polylines whose contact changes with the bounds check"));
	TestTrue(TEXT("some polylines enter their box"), Entering > 0);
	TestTrue(TEXT("some polylines are rejected by their bounds"), RejectedByBounds > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LaneRowsPropertyTest,
	"Project.Unit Tests.GraphFormatter.K2Geometry.LaneRowsForCellsProperty",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LaneRowsPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FPropertyLog Log;
	const FLaneRowsCase Boundaries[] = {
		{ 7,   2857, 10000 },
        { 131, 229,  10000 },
        { 1,   9999, 10000 },
        { 5,   128,  64    },
        { 1,   128,  48    },
        { 0,   128,  128   },
	};
	for (const FLaneRowsCase& Boundary : Boundaries)
	{
		CheckLaneRows(Boundary.Cells, Boundary.Cell, Boundary.RowPitch, Log);
	}
	FRandomStream Stream(PropertySeed);
	for (int32 Case = 0; Case < RandomCaseCount; ++Case)
	{
		CheckLaneRows(
			Stream.RandRange(0, MaximumCells), Stream.RandRange(1, MaximumGraphUnits), Stream.RandRange(1, MaximumGraphUnits), Log
		);
	}
	ReportPropertyLog(*this, Log, TEXT("row counts that differ from max(1, floor(cells * cell / row pitch))"));
	TestEqual(TEXT("without a row pitch the cells are the rows"), LaneRowsForCells(12, 128.0, 0.0), 12);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RefinementCaseKeysTest,
	"Project.Unit Tests.GraphFormatter.K2Refinement.CaseDistinctNodeKeysKeepTheirPositions",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RefinementCaseKeysTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	K2Layout::FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(SnapshotNode(TEXT("N")));
	Snapshot.Nodes.Add(SnapshotNode(TEXT("n")));
	K2Layout::FLayoutPlan Plan;
	const FVector2D Upper(0.0, 0.0);
	const FVector2D Lower(512.0, 256.0);
	Plan.Nodes.Add(PlannedNode(TEXT("N"), Upper));
	Plan.Nodes.Add(PlannedNode(TEXT("n"), Lower));
	const TOptional<K2Layout::FGraphSnapshot> Refined = SnapshotAtPlannedPositions(Snapshot, Plan);
	if (!TestTrue(TEXT("every node has a planned position"), Refined.IsSet())) { return true; }
	const FVector2D UpperAt = Refined->Nodes[0].OriginalPosition;
	const FVector2D LowerAt = Refined->Nodes[1].OriginalPosition;
	TestTrue(*FString::Printf(TEXT("'N' keeps its own position (got %s)"), *DescribePoint(UpperAt)), UpperAt.Equals(Upper));
	TestTrue(*FString::Printf(TEXT("'n' keeps its own position (got %s)"), *DescribePoint(LowerAt)), LowerAt.Equals(Lower));
	return true;
}
} // namespace GraphFormatter::K2::GeometryTests

#endif
