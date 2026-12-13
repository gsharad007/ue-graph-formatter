constexpr int32 MaxSliceJoinSteps = 32;

enum class ESliceSide : uint8
{
	Below,
	Above,
};

enum class ESliceMembership : uint8
{
	Inside,
	Leaving,
};

enum class ESliceCommentMode : uint8
{
	Ignore,
	Respect,
};

struct FSliceComments
{
	ESliceCommentMode Mode{ ESliceCommentMode::Ignore };
	double Padding{ 0.0 };
	TArray<TArray<int32>> NodeGroups;
};

struct FSliceMember
{
	int32 Node{ INDEX_NONE };
	int32 Vertex{ INDEX_NONE };
	TArray<int32> Key;
	int32 Join{ INDEX_NONE };
	ESliceMembership Membership{ ESliceMembership::Inside };
};

struct FSliceReader
{
	TConstArrayView<int32> Key;
	int32 Join{ INDEX_NONE };
	ESliceMembership Membership{ ESliceMembership::Inside };
};

struct FSliceFitWire
{
	int32 From{ INDEX_NONE };
	FVector2D FromOffset{ FVector2D::ZeroVector };
	int32 To{ INDEX_NONE };
	FVector2D ToOffset{ FVector2D::ZeroVector };
};

struct FSliceFitPath
{
	int32 SourceNode{ INDEX_NONE };
	int32 SourcePort{ INDEX_NONE };
	int32 TargetNode{ INDEX_NONE };
	int32 TargetPort{ INDEX_NONE };
	TConstArrayView<int32> Middle;
	EVertexAnchor MiddleAnchor{ EVertexAnchor::Origin };
};

struct FSliceMemberIndex
{
	TMap<int32, int32> NodeMembers;
	TMap<int32, int32> VertexMembers;
};

struct FSlotSides
{
	int32 AboveCount{ 0 };

	[[nodiscard]]
	bool IsAbove(const int32 Slot) const
	{ return Slot >= 1 && Slot <= AboveCount; }
};

struct FSliceSlot
{
	const TArray<int32>& Prefix;
	int32 Child{ INDEX_NONE };
	FSlotSides Sides;

	[[nodiscard]]
	int32 Depth() const
	{ return Prefix.Num(); }

	[[nodiscard]]
	ESliceSide Side() const
	{ return Sides.IsAbove(Child) ? ESliceSide::Above : ESliceSide::Below; }
};

[[nodiscard]]
FRect UnionRect(const FRect& A, const FRect& B)
{
	return FRect{
		FMath::Min(A.Left, B.Left), FMath::Min(A.Top, B.Top), FMath::Max(A.Right, B.Right), FMath::Max(A.Bottom, B.Bottom)
	};
}

[[nodiscard]]
FRect PadRect(const FRect& Rect, const double Padding)
{ return FRect{ Rect.Left - Padding, Rect.Top - Padding, Rect.Right + Padding, Rect.Bottom + Padding }; }

struct FSliceSpan
{
	double Left{ 0.0 };
	double Right{ 0.0 };
};

struct FSliceExtent
{
	TOptional<FRect> Bounds;
	TOptional<FSliceSpan> OwnWidth;
	TArray<int32> Groups;
	TBitArray<> InSlice;

	void AddSliceRect(const FRect& Rect)
	{ Bounds = Bounds.IsSet() ? UnionRect(Bounds.GetValue(), Rect) : Rect; }

	void AddOwnWidth(const FRect& Rect)
	{
		if (!OwnWidth.IsSet())
		{
			OwnWidth = FSliceSpan{ Rect.Left, Rect.Right };
			return;
		}
		OwnWidth = FSliceSpan{ FMath::Min(OwnWidth->Left, Rect.Left), FMath::Max(OwnWidth->Right, Rect.Right) };
	}

	void NarrowToOwnWidth()
	{
		if (!Bounds.IsSet() || !OwnWidth.IsSet()) { return; }
		Bounds->Left = OwnWidth->Left;
		Bounds->Right = OwnWidth->Right;
	}
};

struct FSliceNeighbours
{
	TArray<const FSliceMember*> Placed;
	TBitArray<> InPlaced;
	TMap<int32, FRect> ForeignFrames;
};

struct FSliceFitItems
{
	TArray<FRect> Items;
	TArray<TPair<int32, FRect>> Frames;
};

struct FSliceNeighbourBox
{
	FRect Rect;
	double Reach{ 0.0 };
};

struct FSliceEdge
{
	ESliceSide Side{ ESliceSide::Below };
	TOptional<double> Value;

	void Add(const double Candidate)
	{
		if (!Value.IsSet())
		{
			Value = Candidate;
			return;
		}
		Value = Side == ESliceSide::Above ? FMath::Min(Value.GetValue(), Candidate) : FMath::Max(Value.GetValue(), Candidate);
	}
};

[[nodiscard]]
bool AreRectsApart(const FRect& A, const FRect& B, const double Clearance)
{
	const bool bApartX = A.Right + Clearance <= B.Left || B.Right + Clearance <= A.Left;
	const bool bApartY = A.Bottom + Clearance <= B.Top || B.Bottom + Clearance <= A.Top;
	return bApartX || bApartY;
}

[[nodiscard]]
bool IsClearInX(const FSliceNeighbourBox& Other, const FRect& Own, const double Clearance)
{
	return Other.Rect.Right + Clearance <= Own.Left - Other.Reach
		|| Own.Right + Other.Reach + Clearance <= Other.Rect.Left;
}

[[nodiscard]]
double FitEdgeValue(const ESliceSide Side, const FSliceNeighbourBox& Other, const FRect& Own, const FRect& Slice)
{
	if (Side == ESliceSide::Above) { return Other.Rect.Top - Other.Reach + (Slice.Bottom - Own.Bottom); }
	return Other.Rect.Bottom + Other.Reach - (Own.Top - Slice.Top);
}

[[nodiscard]]
double WholeSliceEdgeValue(const ESliceSide Side, const FSliceNeighbourBox& Other)
{ return Side == ESliceSide::Above ? Other.Rect.Top - Other.Reach : Other.Rect.Bottom + Other.Reach; }

[[nodiscard]]
int32 SharedPrefixLength(const TConstArrayView<int32> A, const TConstArrayView<int32> B)
{
	int32 Shared = 0;
	while (Shared < A.Num() && Shared < B.Num() && A[Shared] == B[Shared])
	{
		++Shared;
	}
	return Shared;
}

[[nodiscard]]
TConstArrayView<int32> ChainMiddle(const TArray<int32>& Chain)
{ return Chain.Num() > 2 ? TConstArrayView<int32>(Chain).Slice(1, Chain.Num() - 2) : TConstArrayView<int32>(); }

template <typename EdgeType>
[[nodiscard]]
FSliceFitPath MakeFitPath(const EdgeType& Edge, const EVertexAnchor MiddleAnchor)
{
	return FSliceFitPath{
		Edge.SourceNode, Edge.SourcePort, Edge.TargetNode, Edge.TargetPort, ChainMiddle(Edge.Chain), MiddleAnchor
	};
}

[[nodiscard]]
ESliceMembership WireMembership(const TArray<int32>& SourceKey, const TArray<int32>& TargetKey)
{ return SliceKeyHasPrefix(TargetKey, SourceKey) ? ESliceMembership::Inside : ESliceMembership::Leaving; }

[[nodiscard]]
FSliceMember MergeReaders(const int32 Vertex, const TConstArrayView<FSliceReader> Readers)
{
	FSliceMember Member{ INDEX_NONE, Vertex, {}, INDEX_NONE, ESliceMembership::Leaving };
	if (Readers.IsEmpty()) { return Member; }
	Member.Key = TArray<int32>(Readers[0].Key.GetData(), Readers[0].Key.Num());
	Member.Join = Readers[0].Join;
	for (const FSliceReader& Reader : Readers)
	{
		Member.Key.SetNum(SharedPrefixLength(Member.Key, Reader.Key));
		Member.Join = Member.Join == Reader.Join ? Member.Join : INDEX_NONE;
		if (Reader.Membership == ESliceMembership::Inside) { Member.Membership = ESliceMembership::Inside; }
	}
	return Member;
}

[[nodiscard]]
int32 SlotAtDepth(const FSliceMember& Member, const int32 Depth)
{ return Member.Key.Num() == Depth ? 0 : Member.Key[Depth]; }

[[nodiscard]]
bool IsInChildSlice(const FSliceMember& Member, const FSliceSlot& Slot)
{
	const int32 Depth = Slot.Depth();
	return Member.Key.Num() > Depth && Member.Key[Depth] == Slot.Child && SliceKeyHasPrefix(Member.Key, Slot.Prefix);
}

[[nodiscard]]
bool IsPlacedBeside(const FSliceMember& Member, const FSliceSlot& Slot)
{
	const int32 MemberSlot = SlotAtDepth(Member, Slot.Depth());
	if (MemberSlot == 0) { return true; }
	if (Slot.Side() == ESliceSide::Above) { return Slot.Sides.IsAbove(MemberSlot) && MemberSlot > Slot.Child; }
	return !Slot.Sides.IsAbove(MemberSlot) && MemberSlot < Slot.Child;
}

[[nodiscard]]
bool IsSliceNeighbour(const FSliceMember& Member, const FSliceSlot& Slot)
{
	if (!SliceKeyHasPrefix(Member.Key, Slot.Prefix)) { return false; }
	if (IsInChildSlice(Member, Slot)) { return false; }
	if (Member.Membership == ESliceMembership::Leaving) { return false; }
	return IsPlacedBeside(Member, Slot);
}

[[nodiscard]]
bool IsOutsideAnySliceComment(const TArray<int32>& MemberGroups, const TArray<int32>& SliceGroups)
{
	return SliceGroups.ContainsByPredicate([&MemberGroups](const int32 Group) { return !MemberGroups.Contains(Group); });
}

[[nodiscard]]
TArray<TArray<int32>> CollectSlicePrefixes(const TArray<FSliceMember>& Members)
{
	TArray<TArray<int32>> Prefixes;
	for (const FSliceMember& Member : Members)
	{
		for (int32 Length = 0; Length < Member.Key.Num(); ++Length)
		{
			TArray<int32> Prefix(Member.Key.GetData(), Length);
			if (!Prefixes.Contains(Prefix)) { Prefixes.Add(MoveTemp(Prefix)); }
		}
	}
	Prefixes.Sort([](const TArray<int32>& A, const TArray<int32>& B)
				  { return A.Num() != B.Num() ? A.Num() > B.Num() : SliceKeyLess(A, B); });
	return Prefixes;
}

[[nodiscard]]
TArray<int32> SliceChildIndices(const TArray<FSliceMember>& Members, const TArray<int32>& Prefix)
{
	const int32 Depth = Prefix.Num();
	TArray<int32> ChildIndices;
	for (const FSliceMember& Member : Members)
	{
		if (Member.Key.Num() > Depth && SliceKeyHasPrefix(Member.Key, Prefix)) { ChildIndices.AddUnique(Member.Key[Depth]); }
	}
	ChildIndices.Sort();
	return ChildIndices;
}

[[nodiscard]]
TArray<int32> SliceSlotOrder(const TArray<int32>& ChildIndices, const FSlotSides& Sides)
{
	TArray<int32> SlotOrder;
	for (int32 SlotIndex = 1; SlotIndex < ChildIndices.Num(); ++SlotIndex)
	{
		if (!Sides.IsAbove(ChildIndices[SlotIndex])) { SlotOrder.Add(ChildIndices[SlotIndex]); }
	}
	for (int32 SlotIndex = ChildIndices.Num() - 1; SlotIndex >= 1; --SlotIndex)
	{
		if (Sides.IsAbove(ChildIndices[SlotIndex])) { SlotOrder.Add(ChildIndices[SlotIndex]); }
	}
	return SlotOrder;
}
