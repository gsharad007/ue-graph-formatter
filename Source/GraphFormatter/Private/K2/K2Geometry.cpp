/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2Geometry.h"

namespace GraphFormatter::K2
{
// WHY: defined out of line; inlined with constant axis-parallel inputs, MSVC reports C4723 on the guarded division.
// Liang-Barsky clipping: https://en.wikipedia.org/wiki/Liang%E2%80%93Barsky_algorithm
TOptional<FVector2D> ClippedSegmentMidpoint(const FVector2D Start, const FVector2D End, const FBox2D& Box)
{
	if (Box.Min.X > Box.Max.X || Box.Min.Y > Box.Max.Y) { return {}; }
	const FVector2D Delta = End - Start;
	double Enter = 0.0;
	double Leave = 1.0;
	const auto Clip =
		[&Enter, &Leave](const double Origin, const double Direction, const double Minimum, const double Maximum)
	{
		if (FMath::IsNearlyZero(Direction)) { return Origin >= Minimum && Origin <= Maximum; }
		double First = (Minimum - Origin) / Direction;
		double Second = (Maximum - Origin) / Direction;
		if (First > Second) { Swap(First, Second); }
		Enter = FMath::Max(Enter, First);
		Leave = FMath::Min(Leave, Second);
		return Enter <= Leave;
	};
	if (!Clip(Start.X, Delta.X, Box.Min.X, Box.Max.X) || !Clip(Start.Y, Delta.Y, Box.Min.Y, Box.Max.Y)) { return {}; }
	return Start + Delta * ((Enter + Leave) * 0.5);
}
} // namespace GraphFormatter::K2
