/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

namespace GraphFormatter::K2
{
inline constexpr double BoxInteriorMargin = 1.0;
inline constexpr double CrossProductMargin = 1.0;
inline constexpr double LaneRowQuotientSlack = 1.0e-6;

enum class EBoundsPrefilter : uint8
{
	Skip,
	Apply,
};

enum class EPolylineBoxContact : uint8
{
	Clear,
	EntersInterior,
};

[[nodiscard]]
TOptional<FVector2D> ClippedSegmentMidpoint(FVector2D Start, FVector2D End, const FBox2D& Box);

[[nodiscard]]
inline bool IsStrictlyInsideBox(const FVector2D Point, const FBox2D& Box)
{
	return Point.X > Box.Min.X + BoxInteriorMargin && Point.X < Box.Max.X - BoxInteriorMargin
		&& Point.Y > Box.Min.Y + BoxInteriorMargin && Point.Y < Box.Max.Y - BoxInteriorMargin;
}

[[nodiscard]]
inline bool SegmentMissesBoxRange(const FVector2D Start, const FVector2D End, const FBox2D& Box)
{
	return FMath::Max(Start.X, End.X) <= Box.Min.X || FMath::Min(Start.X, End.X) >= Box.Max.X
		|| FMath::Max(Start.Y, End.Y) <= Box.Min.Y || FMath::Min(Start.Y, End.Y) >= Box.Max.Y;
}

[[nodiscard]]
inline double CrossOf(const FVector2D A, const FVector2D B, const FVector2D C)
{ return (B.X - A.X) * (C.Y - A.Y) - (B.Y - A.Y) * (C.X - A.X); }

[[nodiscard]]
inline bool HaveStrictlyOppositeSigns(const double First, const double Second)
{
	return (First > CrossProductMargin && Second < -CrossProductMargin)
		|| (First < -CrossProductMargin && Second > CrossProductMargin);
}

[[nodiscard]]
inline bool SegmentsCrossStrictly(const FVector2D A, const FVector2D B, const FVector2D C, const FVector2D D)
{
	return HaveStrictlyOppositeSigns(CrossOf(A, B, C), CrossOf(A, B, D))
		&& HaveStrictlyOppositeSigns(CrossOf(C, D, A), CrossOf(C, D, B));
}

[[nodiscard]]
inline bool SegmentIntersectsBoxInterior(const FVector2D Start, const FVector2D End, const FBox2D& Box)
{
	if (SegmentMissesBoxRange(Start, End, Box)) { return false; }
	if (IsStrictlyInsideBox((Start + End) * 0.5, Box)) { return true; }
	const FVector2D TopLeft = Box.Min;
	const FVector2D TopRight(Box.Max.X, Box.Min.Y);
	const FVector2D BottomLeft(Box.Min.X, Box.Max.Y);
	const FVector2D BottomRight = Box.Max;
	if (SegmentsCrossStrictly(Start, End, TopLeft, TopRight) || SegmentsCrossStrictly(Start, End, TopRight, BottomRight)
		|| SegmentsCrossStrictly(Start, End, BottomRight, BottomLeft)
		|| SegmentsCrossStrictly(Start, End, BottomLeft, TopLeft))
	{
		return true;
	}
	const TOptional<FVector2D> Inside = ClippedSegmentMidpoint(Start, End, Box);
	return Inside.IsSet() && IsStrictlyInsideBox(Inside.GetValue(), Box);
}

[[nodiscard]]
inline FBox2D PolylineBounds(const TConstArrayView<FVector2D> Points)
{
	FBox2D Bounds(EForceInit::ForceInit);
	for (const FVector2D& Point : Points)
	{
		Bounds += Point;
	}
	return Bounds;
}

struct FBoundedPolyline
{
	TConstArrayView<FVector2D> Points;
	FBox2D Bounds{ EForceInit::ForceInit };
};

[[nodiscard]]
inline FBoundedPolyline MakeBoundedPolyline(const TConstArrayView<FVector2D> Points)
{ return FBoundedPolyline{ Points, PolylineBounds(Points) }; }

[[nodiscard]]
inline EPolylineBoxContact SegmentsContactWithBoxInterior(const TConstArrayView<FVector2D> Points, const FBox2D& Box)
{
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		if (SegmentIntersectsBoxInterior(Points[Index - 1], Points[Index], Box))
		{
			return EPolylineBoxContact::EntersInterior;
		}
	}
	return EPolylineBoxContact::Clear;
}

[[nodiscard]]
inline EPolylineBoxContact BoundedPolylineContact(const FBoundedPolyline& Polyline, const FBox2D& Box)
{
	if (SegmentMissesBoxRange(Polyline.Bounds.Min, Polyline.Bounds.Max, Box)) { return EPolylineBoxContact::Clear; }
	return SegmentsContactWithBoxInterior(Polyline.Points, Box);
}

[[nodiscard]]
inline EPolylineBoxContact PolylineContactWithBoxInterior(
	const TConstArrayView<FVector2D> Points, const FBox2D& Box, const EBoundsPrefilter Prefilter
)
{
	if (Prefilter == EBoundsPrefilter::Apply) { return BoundedPolylineContact(MakeBoundedPolyline(Points), Box); }
	return SegmentsContactWithBoxInterior(Points, Box);
}

[[nodiscard]]
inline bool HasPositiveAreaIntersection(const FBox2D& First, const FBox2D& Second, const double Tolerance)
{
	return First.Min.X < Second.Max.X - Tolerance && Second.Min.X < First.Max.X - Tolerance
		&& First.Min.Y < Second.Max.Y - Tolerance && Second.Min.Y < First.Max.Y - Tolerance;
}

[[nodiscard]]
inline bool StrictlyContains(const FBox2D& Outer, const FBox2D& Inner)
{
	if (!Outer.bIsValid || !Inner.bIsValid) { return false; }
	const bool bContains = Inner.Min.X >= Outer.Min.X && Inner.Max.X <= Outer.Max.X && Inner.Min.Y >= Outer.Min.Y
						&& Inner.Max.Y <= Outer.Max.Y;
	const FVector2D OuterSize = Outer.GetSize();
	const FVector2D InnerSize = Inner.GetSize();
	return bContains && (OuterSize.X > InnerSize.X || OuterSize.Y > InnerSize.Y);
}

[[nodiscard]]
inline int32 LaneRowsForCells(const int32 Cells, const double Cell, const double RowPitch)
{
	if (RowPitch > 0.0)
	{
		return FMath::Max(1, FMath::FloorToInt32(static_cast<double>(Cells) * Cell / RowPitch + LaneRowQuotientSlack));
	}
	return Cells;
}
} // namespace GraphFormatter::K2
