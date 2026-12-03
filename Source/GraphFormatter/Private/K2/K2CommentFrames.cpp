/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2CommentFrames.h"

namespace GraphFormatter::K2
{
FBox2D MakeCommentFrame(const TConstArrayView<FBox2D> MemberBoxes, const double Padding, const double Grid)
{
	FBox2D Box(EForceInit::ForceInit);
	for (const FBox2D& Member : MemberBoxes)
	{
		Box += Member;
	}
	if (!Box.bIsValid) { return Box; }
	Box = Box.ExpandBy(FMath::Max(0.0, Padding));
	const double Step = FMath::Max(1.0, Grid);
	Box.Min.X = FMath::FloorToDouble(Box.Min.X / Step) * Step;
	Box.Min.Y = FMath::FloorToDouble(Box.Min.Y / Step) * Step;
	Box.Max.X = FMath::CeilToDouble(Box.Max.X / Step) * Step;
	Box.Max.Y = FMath::CeilToDouble(Box.Max.Y / Step) * Step;
	return Box;
}

namespace
{
TArray<FBox2D> MakeGroupFrames(
	const TConstArrayView<FBox2D> NodeBoxes, const TConstArrayView<TArray<int32>> Groups, const double Padding, const double Grid
)
{
	TArray<FBox2D> Frames;
	Frames.Reserve(Groups.Num());
	for (const TArray<int32>& Group : Groups)
	{
		TArray<FBox2D> Boxes;
		Boxes.Reserve(Group.Num());
		for (const int32 Member : Group)
		{
			Boxes.Add(NodeBoxes[Member]);
		}
		Frames.Add(MakeCommentFrame(Boxes, Padding, Grid));
	}
	return Frames;
}

bool SharesMember(const TArray<int32>& First, const TArray<int32>& Second)
{
	return First.ContainsByPredicate([&Second](const int32 Member) { return Second.Contains(Member); });
}

// Same test as the C1 report: touching boxes count as overlapping.
bool FramesMeet(const TConstArrayView<TArray<int32>> Groups, const TArray<FBox2D>& Frames, const int32 First, const int32 Second)
{
	return !Groups[First].IsEmpty() && !Groups[Second].IsEmpty() && !SharesMember(Groups[First], Groups[Second])
		&& Frames[First].Intersect(Frames[Second]);
}
bool EnclosesStrictly(const FBox2D& Outer, const FBox2D& Inner)
{
	if (!Outer.bIsValid || !Inner.bIsValid) { return false; }
	const bool bContains = Inner.Min.X >= Outer.Min.X && Inner.Max.X <= Outer.Max.X && Inner.Min.Y >= Outer.Min.Y
						&& Inner.Max.Y <= Outer.Max.Y;
	const FVector2D OuterSize = Outer.GetSize();
	const FVector2D InnerSize = Inner.GetSize();
	return bContains && (OuterSize.X > InnerSize.X || OuterSize.Y > InnerSize.Y);
}

/** One side shift of Pushed past Kept, moving the nodes at or right of Line in rows BandTop..BandBottom. */
TOptional<FCommentFrameSideShift> TrySideShift(
	TConstArrayView<FBox2D> NodeBoxes,
	TConstArrayView<TArray<int32>> Groups,
	const TArray<FBox2D>& Frames,
	double Padding,
	double Grid,
	int32 Kept,
	int32 Pushed,
	double Line,
	double Delta,
	double BandTop,
	double BandBottom
);
} // namespace

TArray<TArray<int32>> SplitCommentSlices(
	const TConstArrayView<FBox2D> NodeBoxes,
	const TConstArrayView<bool> Counted,
	const TConstArrayView<int32> Members,
	const double Padding,
	const double Grid,
	const double SliceGap
)
{
	const auto BoxOf = [&](const TArray<int32>& Slice)
	{
		TArray<FBox2D> Boxes;
		for (const int32 Member : Slice)
		{
			Boxes.Add(NodeBoxes[Member]);
		}
		return MakeCommentFrame(Boxes, Padding, Grid);
	};
	const auto CountEnclosed = [&](const FBox2D& Frame, const TConstArrayView<int32> Excluded)
	{
		int32 Count = 0;
		for (int32 Node = 0; Node < NodeBoxes.Num(); ++Node)
		{
			const bool bCounted = Counted.IsValidIndex(Node) && Counted[Node] && !Excluded.Contains(Node);
			Count += bCounted && EnclosesStrictly(Frame, NodeBoxes[Node]) ? 1 : 0;
		}
		return Count;
	};
	TArray<int32> Whole(Members.GetData(), Members.Num());
	TArray<int32> Sorted = Whole;
	Sorted.StableSort([&NodeBoxes](const int32 Left, const int32 Right)
					  { return NodeBoxes[Left].Min.Y < NodeBoxes[Right].Min.Y; });
	TArray<TArray<int32>> Slices;
	double SliceBottom = TNumericLimits<double>::Lowest();
	for (const int32 Member : Sorted)
	{
		if (Slices.IsEmpty() || NodeBoxes[Member].Min.Y - SliceBottom >= SliceGap) { Slices.AddDefaulted(); }
		Slices.Last().Add(Member);
		SliceBottom = FMath::Max(SliceBottom, NodeBoxes[Member].Max.Y);
	}
	for (int32 Index = Slices.Num() - 1; Index > 0; --Index)
	{
		TArray<int32> Joined = Slices[Index - 1];
		Joined.Append(Slices[Index]);
		if (CountEnclosed(BoxOf(Joined), Members)
			<= CountEnclosed(BoxOf(Slices[Index - 1]), Members) + CountEnclosed(BoxOf(Slices[Index]), Members))
		{
			Slices[Index - 1].Append(Slices[Index]);
			Slices.RemoveAt(Index);
		}
	}
	if (Slices.Num() < 2) { return { MoveTemp(Whole) }; }
	int32 SplitEnclosed = 0;
	for (const TArray<int32>& Slice : Slices)
	{
		SplitEnclosed += CountEnclosed(BoxOf(Slice), Slice);
	}
	if (SplitEnclosed >= CountEnclosed(BoxOf(Whole), Members)) { return { MoveTemp(Whole) }; }
	return Slices;
}

TOptional<FCommentFrameShift> FindCommentFrameShift(
	const TConstArrayView<FBox2D> NodeBoxes,
	const TConstArrayView<TArray<int32>> Groups,
	const double Padding,
	const double Grid,
	const double Cell
)
{
	const TArray<FBox2D> Frames = MakeGroupFrames(NodeBoxes, Groups, Padding, Grid);
	TOptional<FCommentFrameShift> Best;
	for (int32 First = 0; First < Groups.Num(); ++First)
	{
		for (int32 Second = First + 1; Second < Groups.Num(); ++Second)
		{
			if (!FramesMeet(Groups, Frames, First, Second)) { continue; }
			for (const bool bFirstAbove : { true, false })
			{
				const int32 Upper = bFirstAbove ? First : Second;
				const int32 Lower = bFirstAbove ? Second : First;
				const double Line = Frames[Lower].Min.Y;
				const bool bSeparated = !Groups[Upper].ContainsByPredicate([&](const int32 Member)
																		   { return NodeBoxes[Member].Min.Y >= Line; });
				if (!bSeparated || (Best.IsSet() && Line >= Best->Line)) { continue; }
				const double Needed = Frames[Upper].Max.Y + FMath::Max(1.0, Grid) - Line;
				const double Step = FMath::Max(1.0, Cell);
				Best = FCommentFrameShift{ Line, FMath::CeilToDouble(Needed / Step) * Step };
			}
		}
	}
	return Best;
}

TOptional<FCommentFrameSideShift> FindCommentFrameSideShift(
	const TConstArrayView<FBox2D> NodeBoxes,
	const TConstArrayView<int32> NodeBands,
	const TConstArrayView<TArray<int32>> Groups,
	const double Padding,
	const double Grid,
	const double Cell
)
{
	const TArray<FBox2D> Frames = MakeGroupFrames(NodeBoxes, Groups, Padding, Grid);
	const auto BandOf = [&NodeBands](const int32 Node)
	{ return NodeBands.IsValidIndex(Node) ? NodeBands[Node] : INDEX_NONE; };
	TArray<TPair<int32, int32>> Pairs;
	for (int32 First = 0; First < Groups.Num(); ++First)
	{
		for (int32 Second = First + 1; Second < Groups.Num(); ++Second)
		{
			if (!FramesMeet(Groups, Frames, First, Second)) { continue; }
			const bool bFirstLeft = Frames[First].Min.X <= Frames[Second].Min.X;
			Pairs.Add(bFirstLeft ? TPair<int32, int32>(First, Second) : TPair<int32, int32>(Second, First));
		}
	}
	Pairs.StableSort([&Frames](const TPair<int32, int32>& Left, const TPair<int32, int32>& Right)
					 { return Frames[Left.Value].Min.X < Frames[Right.Value].Min.X; });
	for (const TPair<int32, int32>& Pair : Pairs)
	{
		const int32 Kept = Pair.Key;
		const int32 Pushed = Pair.Value;
		const double Line = Frames[Pushed].Min.X;
		TSet<int32> Bands;
		const double FramesTop = FMath::Min(Frames[Kept].Min.Y, Frames[Pushed].Min.Y);
		const double FramesBottom = FMath::Max(Frames[Kept].Max.Y, Frames[Pushed].Max.Y);
		double PieceTop = FramesTop;
		double PieceBottom = FramesBottom;
		for (const int32 Group : { Kept, Pushed })
		{
			for (const int32 Member : Groups[Group])
			{
				if (BandOf(Member) != INDEX_NONE) { Bands.Add(BandOf(Member)); }
			}
		}
		for (int32 Node = 0; Node < NodeBoxes.Num(); ++Node)
		{
			if (BandOf(Node) == INDEX_NONE || !Bands.Contains(BandOf(Node))) { continue; }
			PieceTop = FMath::Min(PieceTop, NodeBoxes[Node].Min.Y);
			PieceBottom = FMath::Max(PieceBottom, NodeBoxes[Node].Max.Y);
		}
		const double Step = FMath::Max(1.0, Cell);
		const double Delta = FMath::CeilToDouble((Frames[Kept].Max.X + FMath::Max(1.0, Grid) - Line) / Step) * Step;
		if (Delta <= 0.0) { continue; }
		const TOptional<FCommentFrameSideShift> Shift =
			TrySideShift(NodeBoxes, Groups, Frames, Padding, Grid, Kept, Pushed, Line, Delta, PieceTop, PieceBottom);
		if (Shift.IsSet()) { return Shift; }
		const bool bNarrower = PieceTop < FramesTop || PieceBottom > FramesBottom;
		if (!bNarrower) { continue; }
		const TOptional<FCommentFrameSideShift> Narrow =
			TrySideShift(NodeBoxes, Groups, Frames, Padding, Grid, Kept, Pushed, Line, Delta, FramesTop, FramesBottom);
		if (Narrow.IsSet()) { return Narrow; }
	}
	return {};
}

namespace
{
TOptional<FCommentFrameSideShift> TrySideShift(
	const TConstArrayView<FBox2D> NodeBoxes,
	const TConstArrayView<TArray<int32>> Groups,
	const TArray<FBox2D>& Frames,
	const double Padding,
	const double Grid,
	const int32 Kept,
	const int32 Pushed,
	const double Line,
	const double Delta,
	const double BandTop,
	const double BandBottom
)
{
	{
		TArray<bool> Moves;
		Moves.Init(false, NodeBoxes.Num());
		TArray<int32> MovedNodes;
		for (int32 Node = 0; Node < NodeBoxes.Num(); ++Node)
		{
			const FBox2D& NodeBox = NodeBoxes[Node];
			if (NodeBox.Min.X >= Line && NodeBox.Min.Y < BandBottom && NodeBox.Max.Y > BandTop
				&& !Groups[Kept].Contains(Node))
			{
				Moves[Node] = true;
				MovedNodes.Add(Node);
			}
		}
		TArray<FBox2D> MovedBoxes(NodeBoxes.GetData(), NodeBoxes.Num());
		for (const int32 Node : MovedNodes)
		{
			MovedBoxes[Node] = NodeBoxes[Node].ShiftBy(FVector2D(Delta, 0.0));
		}
		const bool bLandsOnNode = MovedNodes.ContainsByPredicate(
			[&](const int32 Node)
			{
				for (int32 Other = 0; Other < NodeBoxes.Num(); ++Other)
				{
					const FBox2D& Box = MovedBoxes[Other];
					const FBox2D& Moved = MovedBoxes[Node];
					if (!Moves[Other] && Moved.Min.X < Box.Max.X && Box.Min.X < Moved.Max.X && Moved.Min.Y < Box.Max.Y
						&& Box.Min.Y < Moved.Max.Y)
					{
						return true;
					}
				}
				return false;
			}
		);
		if (bLandsOnNode) { return {}; }
		bool bSplitsComment = false;
		for (int32 Group = 0; Group < Groups.Num() && !bSplitsComment; ++Group)
		{
			const TArray<int32>& Members = Groups[Group];
			const bool bHoldsPair = SharesMember(Members, Groups[Kept]) && SharesMember(Members, Groups[Pushed]);
			if (Group == Kept || Group == Pushed || bHoldsPair) { continue; }
			const bool bAnyMoved = Members.ContainsByPredicate([&Moves](const int32 Member) { return Moves[Member]; });
			const bool bAnyKept = Members.ContainsByPredicate([&Moves](const int32 Member) { return !Moves[Member]; });
			bSplitsComment = bAnyMoved && bAnyKept;
		}
		if (bSplitsComment) { return {}; }
		const TArray<FBox2D> MovedFrames = MakeGroupFrames(MovedBoxes, Groups, Padding, Grid);
		if (FramesMeet(Groups, MovedFrames, Kept, Pushed)) { return {}; }
		bool bNewOverlap = false;
		for (int32 First = 0; First < Groups.Num() && !bNewOverlap; ++First)
		{
			for (int32 Second = First + 1; Second < Groups.Num() && !bNewOverlap; ++Second)
			{
				bNewOverlap = FramesMeet(Groups, MovedFrames, First, Second) && !FramesMeet(Groups, Frames, First, Second);
			}
		}
		if (bNewOverlap) { return {}; }
		return FCommentFrameSideShift{ Line, Delta, BandTop, BandBottom, Kept, Pushed, MoveTemp(MovedNodes) };
	}
}
} // namespace
} // namespace GraphFormatter::K2
