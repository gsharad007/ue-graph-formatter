FK2GraphFormatter::FFormatRun::ECommentBounds FK2GraphFormatter::FFormatRun::ComputeCommentBounds(const int32 CommentIndex)
{
	FCommentRecord& Record = CommentRecords[CommentIndex];
	if (Record.Visit == ECommentVisit::Done) { return ECommentBounds::Planned; }
	if (Record.Visit == ECommentVisit::InProgress)
	{
		Result.Diagnostics.Add(
			FString::Printf(TEXT("Ignored cyclic comment membership at '%s'."), *Record.Comment->GetName())
		);
		return ECommentBounds::Cyclic;
	}
	Record.Visit = ECommentVisit::InProgress;
	FCommentContent Content;
	Content.bAllKept = bKeepAuthoredFrames && !Record.Members.IsEmpty();
	for (UEdGraphNode* Member : Record.Members)
	{
		AddMemberContent(*Member, Content);
	}
	Record.PlannedBounds = Content.Bounds.bIsValid
							 ? InflateBox(Content.Bounds, static_cast<double>(Settings.K2CommentPadding))
							 : Record.OriginalBounds;
	if (Content.bAllKept && Content.KeptShift.IsSet() && Content.Bounds.bIsValid)
	{
		Record.PlannedBounds = KeptFrameBounds(Record.OriginalBounds.ShiftBy(*Content.KeptShift), Record.PlannedBounds, Content.Bounds);
		Record.KeptBlockShift = Content.KeptShift;
	}
	Record.Visit = ECommentVisit::Done;
	CommentApplicationOrder.Add(CommentIndex);
	return ECommentBounds::Planned;
}

void FK2GraphFormatter::FFormatRun::FCommentContent::NoteKept(const FVector2D& Shift)
{
	bAllKept &= !KeptShift.IsSet() || KeptShift->Equals(Shift);
	KeptShift = Shift;
}

TOptional<int32> FK2GraphFormatter::FFormatRun::NestedCommentIndexOf(UEdGraphNode& Member) const
{
	UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(&Member);
	if (Comment == nullptr) { return {}; }
	const int32* Index = CommentRecordIndices.Find(Comment);
	if (Index == nullptr) { return {}; }
	return *Index;
}

void FK2GraphFormatter::FFormatRun::AddMemberContent(UEdGraphNode& Member, FCommentContent& Content)
{
	const TOptional<int32> NestedIndex = NestedCommentIndexOf(Member);
	if (NestedIndex.IsSet()) { AddNestedCommentContent(*NestedIndex, Content); }
	else
	{
		AddMemberNodeContent(Member, Content);
	}
}

void FK2GraphFormatter::FFormatRun::AddNestedCommentContent(const int32 NestedIndex, FCommentContent& Content)
{
	if (ComputeCommentBounds(NestedIndex) == ECommentBounds::Planned)
	{
		Content.Bounds += CommentRecords[NestedIndex].PlannedBounds;
	}
	const TOptional<FVector2D>& NestedShift = CommentRecords[NestedIndex].KeptBlockShift;
	if (NestedShift.IsSet()) { Content.NoteKept(*NestedShift); }
	else
	{
		Content.bAllKept = false;
	}
}

void FK2GraphFormatter::FFormatRun::AddMemberNodeContent(UEdGraphNode& Member, FCommentContent& Content) const
{
	const FVector2D* PinnedPosition = Content.bAllKept ? TidyPinnedPositions->Find(&Member) : nullptr;
	const FVector2D* FinalPosition = FinalNodePositions.Find(&Member);
	if (PinnedPosition != nullptr && FinalPosition != nullptr) { Content.NoteKept(*FinalPosition - *PinnedPosition); }
	else
	{
		Content.bAllKept = false;
	}
	Content.Bounds += FinalBounds(Member);
}

FBox2D FK2GraphFormatter::FFormatRun::KeptFrameBounds(FBox2D Kept, const FBox2D& Fitted, const FBox2D& Content) const
{
	const auto Down = [this](const double Value) { return FMath::FloorToDouble(Value / GridSize) * GridSize; };
	const auto Up = [this](const double Value) { return FMath::CeilToDouble(Value / GridSize) * GridSize; };
	Kept.Min.X = FMath::Max(Kept.Min.X, Down(Fitted.Min.X));
	Kept.Min.Y = FMath::Max(Kept.Min.Y, Down(Fitted.Min.Y));
	Kept.Max.X = FMath::Min(Kept.Max.X, Up(Fitted.Max.X));
	Kept.Max.Y = FMath::Min(Kept.Max.Y, Up(Fitted.Max.Y));
	if (Content.Min.X < Kept.Min.X) { Kept.Min.X = Down(Content.Min.X); }
	if (Content.Min.Y < Kept.Min.Y) { Kept.Min.Y = Down(Content.Min.Y); }
	if (Content.Max.X > Kept.Max.X) { Kept.Max.X = Up(Content.Max.X); }
	if (Content.Max.Y > Kept.Max.Y) { Kept.Max.Y = Up(Content.Max.Y); }
	return Kept;
}
