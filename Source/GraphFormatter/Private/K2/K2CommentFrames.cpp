/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2CommentFrames.h"

#include "K2/K2Geometry.h"

namespace GraphFormatter::K2
{
namespace
{
constexpr double SliceGapCells = 2.0;
constexpr double StillNodeOverlapTolerance = 0.0;

[[nodiscard]]
double CeilToStep(const double Value, const double Step)
{ return FMath::CeilToDouble(Value / Step) * Step; }

[[nodiscard]]
FBox2D SnapOutward(const FBox2D& Box, const double Step)
{
	FBox2D Snapped = Box;
	Snapped.Min.X = FMath::FloorToDouble(Box.Min.X / Step) * Step;
	Snapped.Min.Y = FMath::FloorToDouble(Box.Min.Y / Step) * Step;
	Snapped.Max.X = FMath::CeilToDouble(Box.Max.X / Step) * Step;
	Snapped.Max.Y = FMath::CeilToDouble(Box.Max.Y / Step) * Step;
	return Snapped;
}
} // namespace

FBox2D MakeCommentFrame(const TConstArrayView<FBox2D> MemberBoxes, const double Padding, const double Grid)
{
	FBox2D Box(EForceInit::ForceInit);
	for (const FBox2D& Member : MemberBoxes)
	{
		Box += Member;
	}
	if (!Box.bIsValid) { return Box; }
	return SnapOutward(Box.ExpandBy(FMath::Max(0.0, Padding)), FMath::Max(1.0, Grid));
}

namespace
{
[[nodiscard]]
FBox2D FrameOfMembers(
	const TConstArrayView<FBox2D> NodeBoxes, const TConstArrayView<int32> Members, const FCommentFrameSpacing& Spacing
)
{
	TArray<FBox2D> Boxes;
	Boxes.Reserve(Members.Num());
	for (const int32 Member : Members)
	{
		Boxes.Add(NodeBoxes[Member]);
	}
	return MakeCommentFrame(Boxes, Spacing.Padding, Spacing.Grid);
}

[[nodiscard]]
TArray<FBox2D> MakeGroupFrames(
	const TConstArrayView<FBox2D> NodeBoxes, const TConstArrayView<TArray<int32>> Groups, const FCommentFrameSpacing& Spacing
)
{
	TArray<FBox2D> Frames;
	Frames.Reserve(Groups.Num());
	for (const TArray<int32>& Group : Groups)
	{
		Frames.Add(FrameOfMembers(NodeBoxes, Group, Spacing));
	}
	return Frames;
}

enum class EGroupNesting : uint8
{
	Apart,
	Nested,
};

enum class EGroupCover : uint8
{
	Partial,
	Whole,
};

[[nodiscard]]
EGroupCover GroupCover(const TArray<int32>& Outer, const TArray<int32>& Inner)
{
	const bool bMissing = Inner.ContainsByPredicate([&Outer](const int32 Member) { return !Outer.Contains(Member); });
	return bMissing ? EGroupCover::Partial : EGroupCover::Whole;
}

[[nodiscard]]
EGroupNesting GroupNesting(const TArray<int32>& First, const TArray<int32>& Second)
{
	const bool bNested = GroupCover(First, Second) == EGroupCover::Whole || GroupCover(Second, First) == EGroupCover::Whole;
	return bNested ? EGroupNesting::Nested : EGroupNesting::Apart;
}

enum class EFrameContact : uint8
{
	Apart,
	Meeting,
};

[[nodiscard]]
EFrameContact FrameContactOf(
	const TConstArrayView<TArray<int32>> Groups, const TArray<FBox2D>& Frames, const int32 First, const int32 Second
)
{
	const bool bBothHaveMembers = !Groups[First].IsEmpty() && !Groups[Second].IsEmpty();
	const bool bMeet = bBothHaveMembers && GroupNesting(Groups[First], Groups[Second]) == EGroupNesting::Apart
					&& Frames[First].Intersect(Frames[Second]);
	return bMeet ? EFrameContact::Meeting : EFrameContact::Apart;
}

class FSliceEnclosure
{
public:
	FSliceEnclosure(
		const TConstArrayView<FBox2D> InNodeBoxes,
		const TConstArrayView<EEnclosureCounting> InCounting,
		const FCommentFrameSpacing& InSpacing
	)
		: NodeBoxes(InNodeBoxes)
		, Counting(InCounting)
		, Spacing(InSpacing)
	{
	}

	[[nodiscard]]
	int32 Count(const TConstArrayView<int32> Slice, const TConstArrayView<int32> Excluded) const
	{
		const FBox2D Frame = FrameOfMembers(NodeBoxes, Slice, Spacing);
		int32 Enclosed = 0;
		for (int32 Node = 0; Node < NodeBoxes.Num(); ++Node)
		{
			const bool bCounted = IsCounted(Node) && !Excluded.Contains(Node);
			Enclosed += bCounted && StrictlyContains(Frame, NodeBoxes[Node]) ? 1 : 0;
		}
		return Enclosed;
	}

private:
	[[nodiscard]]
	bool IsCounted(const int32 Node) const
	{ return Counting.IsValidIndex(Node) && Counting[Node] == EEnclosureCounting::Count; }

	TConstArrayView<FBox2D> NodeBoxes;
	TConstArrayView<EEnclosureCounting> Counting;
	FCommentFrameSpacing Spacing;
};

[[nodiscard]]
TArray<int32> MembersTopToBottom(const TConstArrayView<FBox2D> NodeBoxes, const TConstArrayView<int32> Members)
{
	TArray<int32> Sorted(Members.GetData(), Members.Num());
	Sorted.StableSort([&NodeBoxes](const int32 Left, const int32 Right)
					  { return NodeBoxes[Left].Min.Y < NodeBoxes[Right].Min.Y; });
	return Sorted;
}

[[nodiscard]]
TArray<TArray<int32>> SlicesSeparatedByGap(
	const TConstArrayView<FBox2D> NodeBoxes, const TArray<int32>& SortedMembers, const double SliceGap
)
{
	TArray<TArray<int32>> Slices;
	double SliceBottom = TNumericLimits<double>::Lowest();
	for (const int32 Member : SortedMembers)
	{
		if (Slices.IsEmpty() || NodeBoxes[Member].Min.Y - SliceBottom >= SliceGap) { Slices.AddDefaulted(); }
		Slices.Last().Add(Member);
		SliceBottom = FMath::Max(SliceBottom, NodeBoxes[Member].Max.Y);
	}
	return Slices;
}

void MergeSlicesThatEncloseNoMore(
	TArray<TArray<int32>>& Slices, const FSliceEnclosure& Enclosure, const TConstArrayView<int32> Members
)
{
	for (int32 Index = Slices.Num() - 1; Index > 0; --Index)
	{
		TArray<int32> Joined = Slices[Index - 1];
		Joined.Append(Slices[Index]);
		const int32 Separate = Enclosure.Count(Slices[Index - 1], Members) + Enclosure.Count(Slices[Index], Members);
		if (Enclosure.Count(Joined, Members) > Separate) { continue; }
		Slices[Index - 1].Append(Slices[Index]);
		Slices.RemoveAt(Index);
	}
}

[[nodiscard]]
int32 EnclosedBySlices(const TArray<TArray<int32>>& Slices, const FSliceEnclosure& Enclosure)
{
	int32 Enclosed = 0;
	for (const TArray<int32>& Slice : Slices)
	{
		Enclosed += Enclosure.Count(Slice, Slice);
	}
	return Enclosed;
}
} // namespace

TArray<TArray<int32>> SplitCommentSlices(
	const TConstArrayView<FBox2D> NodeBoxes,
	const TConstArrayView<EEnclosureCounting> Counting,
	const TConstArrayView<int32> Members,
	const FCommentFrameSpacing& Spacing
)
{
	const FSliceEnclosure Enclosure(NodeBoxes, Counting, Spacing);
	const TArray<int32> SortedMembers = MembersTopToBottom(NodeBoxes, Members);
	TArray<TArray<int32>> Slices = SlicesSeparatedByGap(NodeBoxes, SortedMembers, SliceGapCells * Spacing.Cell);
	MergeSlicesThatEncloseNoMore(Slices, Enclosure, Members);
	TArray<int32> Whole(Members.GetData(), Members.Num());
	if (Slices.Num() < 2) { return { MoveTemp(Whole) }; }
	if (EnclosedBySlices(Slices, Enclosure) >= Enclosure.Count(Whole, Members)) { return { MoveTemp(Whole) }; }
	return Slices;
}

namespace
{
struct FFrameScene
{
	TConstArrayView<FBox2D> NodeBoxes;
	TConstArrayView<TArray<int32>> Groups;
	FCommentFrameSpacing Spacing;
	TArray<FBox2D> Frames;
};

[[nodiscard]]
FFrameScene MakeFrameScene(
	const TConstArrayView<FBox2D> NodeBoxes, const TConstArrayView<TArray<int32>> Groups, const FCommentFrameSpacing& Spacing
)
{ return FFrameScene{ NodeBoxes, Groups, Spacing, MakeGroupFrames(NodeBoxes, Groups, Spacing) }; }

class FDownShiftSearch
{
public:
	explicit FDownShiftSearch(const FFrameScene& InScene)
		: Scene(InScene)
	{
	}

	[[nodiscard]]
	TOptional<FCommentFrameShift> Find() const
	{
		TOptional<FCommentFrameShift> Best;
		for (int32 First = 0; First < Scene.Groups.Num(); ++First)
		{
			for (int32 Second = First + 1; Second < Scene.Groups.Num(); ++Second)
			{
				ConsiderPair(First, Second, Best);
			}
		}
		return Best;
	}

private:
	void ConsiderPair(const int32 First, const int32 Second, TOptional<FCommentFrameShift>& Best) const
	{
		if (FrameContactOf(Scene.Groups, Scene.Frames, First, Second) == EFrameContact::Apart) { return; }
		ConsiderUpperLower(First, Second, Best);
		ConsiderUpperLower(Second, First, Best);
	}

	void ConsiderUpperLower(const int32 Upper, const int32 Lower, TOptional<FCommentFrameShift>& Best) const
	{
		const double Line = Scene.Frames[Lower].Min.Y;
		const bool bNotHigherThanBest = Best.IsSet() && Line >= Best->Line;
		if (!IsGroupAboveLine(Upper, Line) || bNotHigherThanBest) { return; }
		const double Needed = Scene.Frames[Upper].Max.Y + FMath::Max(1.0, Scene.Spacing.Grid) - Line;
		Best = FCommentFrameShift{ Line, CeilToStep(Needed, FMath::Max(1.0, Scene.Spacing.Cell)) };
	}

	[[nodiscard]]
	bool IsGroupAboveLine(const int32 Group, const double Line) const
	{
		return !Scene.Groups[Group].ContainsByPredicate([this, Line](const int32 Member)
														{ return Scene.NodeBoxes[Member].Min.Y >= Line; });
	}

	const FFrameScene& Scene;
};
} // namespace

TOptional<FCommentFrameShift> FindCommentFrameShift(
	const TConstArrayView<FBox2D> NodeBoxes, const TConstArrayView<TArray<int32>> Groups, const FCommentFrameSpacing& Spacing
)
{
	const FFrameScene Scene = MakeFrameScene(NodeBoxes, Groups, Spacing);
	return FDownShiftSearch(Scene).Find();
}

namespace
{
struct FBandSpan
{
	double Top = 0.0;
	double Bottom = 0.0;
};

struct FSideShiftCandidate
{
	int32 Kept = INDEX_NONE;
	int32 Pushed = INDEX_NONE;
	double Line = 0.0;
	double Delta = 0.0;
	FBandSpan Band;
};

[[nodiscard]]
bool IsWider(const FBandSpan& Span, const FBandSpan& Other)
{ return Span.Top < Other.Top || Span.Bottom > Other.Bottom; }

[[nodiscard]]
TBitArray<> MaskOf(const TArray<int32>& Indices, const int32 Count)
{
	TBitArray<> Mask(false, Count);
	for (const int32 Index : Indices)
	{
		Mask[Index] = true;
	}
	return Mask;
}

[[nodiscard]]
bool IsPartlyMoved(const TArray<int32>& Members, const TBitArray<>& MovedMask)
{
	const bool bAnyMoved = Members.ContainsByPredicate([&MovedMask](const int32 Member) { return MovedMask[Member]; });
	const bool bAnyKept = Members.ContainsByPredicate([&MovedMask](const int32 Member) { return !MovedMask[Member]; });
	return bAnyMoved && bAnyKept;
}

[[nodiscard]]
bool OverlapsStillNode(const FBox2D& Moved, const TBitArray<>& MovedMask, const TArray<FBox2D>& Boxes)
{
	for (int32 Other = 0; Other < Boxes.Num(); ++Other)
	{
		if (!MovedMask[Other] && HasPositiveAreaIntersection(Moved, Boxes[Other], StillNodeOverlapTolerance))
		{
			return true;
		}
	}
	return false;
}

class FSideShiftSearch
{
public:
	FSideShiftSearch(const FFrameScene& InScene, const TConstArrayView<int32> InNodeBands)
		: Scene(InScene)
		, NodeBands(InNodeBands)
	{
	}

	[[nodiscard]]
	TOptional<FCommentFrameSideShift> Find() const
	{
		for (const TPair<int32, int32>& Pair : MeetingPairsLeftToRight())
		{
			TOptional<FCommentFrameSideShift> Shift = TryPair(Pair.Key, Pair.Value);
			if (Shift.IsSet()) { return Shift; }
		}
		return {};
	}

private:
	[[nodiscard]]
	TArray<TPair<int32, int32>> MeetingPairsLeftToRight() const
	{
		TArray<TPair<int32, int32>> Pairs;
		for (int32 First = 0; First < Scene.Groups.Num(); ++First)
		{
			for (int32 Second = First + 1; Second < Scene.Groups.Num(); ++Second)
			{
				if (FrameContactOf(Scene.Groups, Scene.Frames, First, Second) == EFrameContact::Meeting)
				{
					Pairs.Add(LeftThenRight(First, Second));
				}
			}
		}
		Pairs.StableSort([this](const TPair<int32, int32>& Left, const TPair<int32, int32>& Right)
						 { return Scene.Frames[Left.Value].Min.X < Scene.Frames[Right.Value].Min.X; });
		return Pairs;
	}

	[[nodiscard]]
	TPair<int32, int32> LeftThenRight(const int32 First, const int32 Second) const
	{
		const bool bFirstLeft = Scene.Frames[First].Min.X <= Scene.Frames[Second].Min.X;
		return bFirstLeft ? TPair<int32, int32>(First, Second) : TPair<int32, int32>(Second, First);
	}

	[[nodiscard]]
	TOptional<FCommentFrameSideShift> TryPair(const int32 Kept, const int32 Pushed) const
	{
		const double Line = Scene.Frames[Pushed].Min.X;
		const double Overlap = Scene.Frames[Kept].Max.X + FMath::Max(1.0, Scene.Spacing.Grid) - Line;
		const double Delta = CeilToStep(Overlap, FMath::Max(1.0, Scene.Spacing.Cell));
		if (Delta <= 0.0) { return {}; }
		const FBandSpan FramesSpan = FramePairSpan(Kept, Pushed);
		const FBandSpan PieceSpan = SharedBandSpan(Kept, Pushed, FramesSpan);
		FSideShiftCandidate Candidate{ Kept, Pushed, Line, Delta, PieceSpan };
		TOptional<FCommentFrameSideShift> Shift = TrySideShift(Candidate);
		if (Shift.IsSet() || !IsWider(PieceSpan, FramesSpan)) { return Shift; }
		Candidate.Band = FramesSpan;
		return TrySideShift(Candidate);
	}

	[[nodiscard]]
	FBandSpan FramePairSpan(const int32 Kept, const int32 Pushed) const
	{
		const FBox2D& KeptFrame = Scene.Frames[Kept];
		const FBox2D& PushedFrame = Scene.Frames[Pushed];
		return FBandSpan{ FMath::Min(KeptFrame.Min.Y, PushedFrame.Min.Y), FMath::Max(KeptFrame.Max.Y, PushedFrame.Max.Y) };
	}

	[[nodiscard]]
	int32 BandOf(const int32 Node) const
	{ return NodeBands.IsValidIndex(Node) ? NodeBands[Node] : INDEX_NONE; }

	void AddBandsOf(const int32 Group, TSet<int32>& Bands) const
	{
		for (const int32 Member : Scene.Groups[Group])
		{
			if (BandOf(Member) != INDEX_NONE) { Bands.Add(BandOf(Member)); }
		}
	}

	[[nodiscard]]
	FBandSpan SharedBandSpan(const int32 Kept, const int32 Pushed, const FBandSpan& FramesSpan) const
	{
		TSet<int32> Bands;
		AddBandsOf(Kept, Bands);
		AddBandsOf(Pushed, Bands);
		FBandSpan Span = FramesSpan;
		for (int32 Node = 0; Node < Scene.NodeBoxes.Num(); ++Node)
		{
			if (BandOf(Node) == INDEX_NONE || !Bands.Contains(BandOf(Node))) { continue; }
			Span.Top = FMath::Min(Span.Top, Scene.NodeBoxes[Node].Min.Y);
			Span.Bottom = FMath::Max(Span.Bottom, Scene.NodeBoxes[Node].Max.Y);
		}
		return Span;
	}

	[[nodiscard]]
	TOptional<FCommentFrameSideShift> TrySideShift(const FSideShiftCandidate& Candidate) const
	{
		TArray<int32> MovedNodes = NodesToPush(Candidate);
		const TBitArray<> MovedMask = MaskOf(MovedNodes, Scene.NodeBoxes.Num());
		const TArray<FBox2D> MovedBoxes = ShiftedBoxes(MovedNodes, Candidate.Delta);
		if (LandsOnStillNode(MovedNodes, MovedMask, MovedBoxes)) { return {}; }
		if (SplitsThirdComment(Candidate, MovedMask)) { return {}; }
		const TArray<FBox2D> MovedFrames = MakeGroupFrames(MovedBoxes, Scene.Groups, Scene.Spacing);
		if (FrameContactOf(Scene.Groups, MovedFrames, Candidate.Kept, Candidate.Pushed) == EFrameContact::Meeting)
		{
			return {};
		}
		if (CreatesNewFrameOverlap(MovedFrames)) { return {}; }
		return FCommentFrameSideShift{
			Candidate.Line, Candidate.Delta,  Candidate.Band.Top,   Candidate.Band.Bottom,
			Candidate.Kept, Candidate.Pushed, MoveTemp(MovedNodes),
		};
	}

	[[nodiscard]]
	TArray<int32> NodesToPush(const FSideShiftCandidate& Candidate) const
	{
		TArray<int32> MovedNodes;
		for (int32 Node = 0; Node < Scene.NodeBoxes.Num(); ++Node)
		{
			const FBox2D& NodeBox = Scene.NodeBoxes[Node];
			const bool bRightOfLine = NodeBox.Min.X >= Candidate.Line;
			const bool bInBand = NodeBox.Min.Y < Candidate.Band.Bottom && NodeBox.Max.Y > Candidate.Band.Top;
			if (bRightOfLine && bInBand && !Scene.Groups[Candidate.Kept].Contains(Node)) { MovedNodes.Add(Node); }
		}
		return MovedNodes;
	}

	[[nodiscard]]
	TArray<FBox2D> ShiftedBoxes(const TArray<int32>& MovedNodes, const double Delta) const
	{
		TArray<FBox2D> MovedBoxes(Scene.NodeBoxes.GetData(), Scene.NodeBoxes.Num());
		for (const int32 Node : MovedNodes)
		{
			MovedBoxes[Node] = Scene.NodeBoxes[Node].ShiftBy(FVector2D(Delta, 0.0));
		}
		return MovedBoxes;
	}

	[[nodiscard]]
	static bool LandsOnStillNode(const TArray<int32>& MovedNodes, const TBitArray<>& MovedMask, const TArray<FBox2D>& MovedBoxes)
	{
		return MovedNodes.ContainsByPredicate([&](const int32 Node)
											  { return OverlapsStillNode(MovedBoxes[Node], MovedMask, MovedBoxes); });
	}

	[[nodiscard]]
	bool SplitsThirdComment(const FSideShiftCandidate& Candidate, const TBitArray<>& MovedMask) const
	{
		for (int32 Group = 0; Group < Scene.Groups.Num(); ++Group)
		{
			if (GroupRoleFor(Group, Candidate) == EGroupRole::PairOrHolder) { continue; }
			if (IsPartlyMoved(Scene.Groups[Group], MovedMask)) { return true; }
		}
		return false;
	}

	enum class EGroupRole : uint8
	{
		Third,
		PairOrHolder,
	};

	[[nodiscard]]
	EGroupRole GroupRoleFor(const int32 Group, const FSideShiftCandidate& Candidate) const
	{
		const TArray<int32>& Members = Scene.Groups[Group];
		const bool bHoldsPair = GroupCover(Members, Scene.Groups[Candidate.Kept]) == EGroupCover::Whole
							 && GroupCover(Members, Scene.Groups[Candidate.Pushed]) == EGroupCover::Whole;
		const bool bPairOrHolder = Group == Candidate.Kept || Group == Candidate.Pushed || bHoldsPair;
		return bPairOrHolder ? EGroupRole::PairOrHolder : EGroupRole::Third;
	}

	[[nodiscard]]
	bool CreatesNewFrameOverlap(const TArray<FBox2D>& MovedFrames) const
	{
		for (int32 First = 0; First < Scene.Groups.Num(); ++First)
		{
			for (int32 Second = First + 1; Second < Scene.Groups.Num(); ++Second)
			{
				if (StartsToMeet(MovedFrames, First, Second)) { return true; }
			}
		}
		return false;
	}

	[[nodiscard]]
	bool StartsToMeet(const TArray<FBox2D>& MovedFrames, const int32 First, const int32 Second) const
	{
		return FrameContactOf(Scene.Groups, MovedFrames, First, Second) == EFrameContact::Meeting
			&& FrameContactOf(Scene.Groups, Scene.Frames, First, Second) == EFrameContact::Apart;
	}

	const FFrameScene& Scene;
	TConstArrayView<int32> NodeBands;
};
} // namespace

TOptional<FCommentFrameSideShift> FindCommentFrameSideShift(
	const TConstArrayView<FBox2D> NodeBoxes,
	const TConstArrayView<int32> NodeBands,
	const TConstArrayView<TArray<int32>> Groups,
	const FCommentFrameSpacing& Spacing
)
{
	const FFrameScene Scene = MakeFrameScene(NodeBoxes, Groups, Spacing);
	return FSideShiftSearch(Scene, NodeBands).Find();
}
} // namespace GraphFormatter::K2
