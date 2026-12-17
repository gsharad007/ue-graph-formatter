// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatSupport2.h"

namespace GraphFormatter::K2
{
namespace Detail
{
FRerouteLanePlanner::FRerouteLanePlanner(
	const FLaneRequest& InRequest,
	const TMap<UEdGraphNode*, FBox2D>& InObstacles,
	TArray<FRerouteLane>& InLanes,
	const FLanePlanOptions& InOptions
)
	: Request(InRequest)
	, Obstacles(InObstacles)
	, Lanes(InLanes)
	, Options(InOptions)
	, Cell(InOptions.Cell)
	, Microgrid(InOptions.Microgrid)
	, KnotHalf(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5)
	, Source(InRequest.Source)
	, Target(InRequest.Target)
	, FirstFreeX(
		  FMath::CeilToDouble((InRequest.Source.X + RerouteKnotWidth * 0.5 + InOptions.Microgrid) / InOptions.Microgrid)
		  * InOptions.Microgrid
	  )
	, bKnotRun(CVarLaneReservesRerouteSpanOnly.GetValueOnAnyThread() != 0)
	, RowPitch(InRequest.RowPitch > 0.0 ? InRequest.RowPitch : InOptions.Cell)
	, ExitSteps(InRequest.bEndAtPreviousExit && InRequest.KnotCount == 0 ? 1 : 0)
	, ColumnSteps(BaseColumnSteps + ExitSteps)
	, bUpFromSource(InRequest.bUpFromSource && !InRequest.bAbove)
	, ColumnNodes(CollectColumnNodes())
{
}

FLanePlan FRerouteLanePlanner::Plan()
{
	Trace = DescribeColumnNodes();
	TOptional<TArray<FVector2D>> Straight = TryStraightRow();
	if (Straight.IsSet())
	{
		AddLane(Straight.GetValue());
		return FLanePlan{ MoveTemp(Straight.GetValue()), ELaneClearance::Clear, {}, MoveTemp(Trace) };
	}
	FLaneChoice Choice = SearchRows();
	KeepInsideRows(Choice);
	KeepOutOfForeignSlices(Choice);
	return Finish(MoveTemp(Choice));
}

TArray<FBox2D> FRerouteLanePlanner::CollectColumnNodes() const
{
	TArray<FBox2D> Nodes;
	if (Request.KnotCount != 0) { return Nodes; }
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (!IsColumnNode(Obstacle)) { continue; }
		const FBox2D& Box = Obstacle.Value;
		Nodes.Add(FBox2D(
			FVector2D(FMath::Max(Box.Min.X, FirstFreeX), Box.Min.Y), FVector2D(FMath::Min(Box.Max.X, Target.X), Box.Max.Y)
		));
	}
	Nodes.Sort([](const FBox2D& A, const FBox2D& B) { return A.Min.X < B.Min.X; });
	return Nodes;
}

bool FRerouteLanePlanner::IsColumnNode(const TPair<UEdGraphNode*, FBox2D>& Obstacle) const
{
	if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { return false; }
	const FBox2D& Box = Obstacle.Value;
	if (Box.Max.X <= Source.X || Box.Min.X >= Target.X || Box.Min.X < Source.X) { return false; }
	const TMap<const UEdGraphNode*, int32>* Components = Request.NodeComponents;
	const int32* SourceComponent = Components != nullptr ? Components->Find(Request.SourceNode) : nullptr;
	if (SourceComponent == nullptr) { return true; }
	const int32* TargetComponent = Components->Find(Request.TargetNode);
	const int32* Component = Components->Find(Obstacle.Key);
	const bool bForeign = Component != nullptr && *Component != *SourceComponent
					   && (TargetComponent == nullptr || *Component != *TargetComponent);
	return !bForeign;
}

TArray<FString> FRerouteLanePlanner::DescribeColumnNodes() const
{
	TArray<FString> Lines;
	if (Request.Trace == ELaneTrace::Off || Request.KnotCount != 0) { return Lines; }
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (!IsColumnNode(Obstacle)) { continue; }
		const FBox2D& Box = Obstacle.Value;
		Lines.Add(
			FString::Printf(
				TEXT("Trace lane column: %s x %.0f..%.0f y %.0f..%.0f"),
				*Obstacle.Key->GetName(),
				Box.Min.X,
				Box.Max.X,
				Box.Min.Y,
				Box.Max.Y
			)
		);
	}
	return Lines;
}

TOptional<TArray<FVector2D>> FRerouteLanePlanner::TryStraightRow() const
{
	if (Request.KnotCount <= 0 || CVarAuthoredReroutesTryStraight.GetValueOnAnyThread() == 0) { return {}; }
	TArray<FVector2D> Straight = StraightCentres();
	const bool bFits = !Straight.IsEmpty() && Straight[0].X - KnotHalf.X >= Source.X + Microgrid;
	if (!bFits || DropDistanceAt(Straight[0].Y) == ELaneDistance::Beyond) { return {}; }
	if (PlannedRowAt(Straight[0].Y, Straight) == ELaneRow::Taken || AnyKnotOnObstacleOrForeignBox(Straight))
	{
		return {};
	}
	if (!RouteIsClear(Straight) || EntersForeignSlice(Straight)) { return {}; }
	return Straight;
}

TArray<FVector2D> FRerouteLanePlanner::StraightCentres() const
{
	const double LastX = FMath::FloorToDouble((Target.X - KnotHalf.X - Microgrid) / Microgrid) * Microgrid;
	if (FMath::Abs(Source.Y - Target.Y) <= ReadabilityEpsilon) { return KnotCentres(LastX, Target.Y); }
	const double Pitch = FMath::CeilToDouble((RerouteKnotWidth + Microgrid) / Microgrid) * Microgrid;
	TArray<FVector2D> Straight;
	for (int32 Index = Request.KnotCount - 1; Index >= 0; --Index)
	{
		Straight.Add(FVector2D(LastX - Pitch * static_cast<double>(Index), Target.Y));
	}
	return Straight;
}

FRerouteLanePlanner::FLaneChoice FRerouteLanePlanner::SearchRows()
{
	FLaneChoice Choice;
	const EPreferredRow Preferred = TryPreferredRow(Choice);
	TracePreferredRow(Preferred);
	if (Preferred == EPreferredRow::Found) { return Choice; }
	SearchRequestedSide(Choice);
	SearchWithCorners(Choice);
	ConsiderOtherSide(Choice);
	return Choice;
}

double FRerouteLanePlanner::PreferredRowY() const
{ return FMath::RoundToDouble(Request.PreferredRow.GetValue() / Microgrid) * Microgrid; }

FRerouteLanePlanner::EPreferredRow FRerouteLanePlanner::TryPreferredRow(FLaneChoice& Choice) const
{
	if (!Request.PreferredRow.IsSet() || Request.KnotCount != 0) { return EPreferredRow::NotFound; }
	const double Y = PreferredRowY();
	if (DropDistanceAt(Y) == ELaneDistance::Beyond) { return EPreferredRow::NotFound; }
	for (int32 Column = 0; Column < ColumnSteps; ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (!LaneIsFree(Y, Centres) || !RouteIsClear(Centres)) { continue; }
		Choice.Chosen = MoveTemp(Centres);
		return EPreferredRow::Found;
	}
	return EPreferredRow::NotFound;
}

void FRerouteLanePlanner::TracePreferredRow(const EPreferredRow Preferred)
{
	if (Request.Trace == ELaneTrace::Off || !Request.PreferredRow.IsSet() || Request.KnotCount != 0) { return; }
	const double Y = PreferredRowY();
	const TCHAR* Outcome = Preferred == EPreferredRow::Found          ? TEXT("taken")
						 : DropDistanceAt(Y) == ELaneDistance::Beyond ? TEXT("beyond the lane distance")
																	  : TEXT("not clear");
	Trace.Add(FString::Printf(TEXT("Trace lane preferred row: %.0f %s"), Y, Outcome));
}

void FRerouteLanePlanner::SearchRequestedSide(FLaneChoice& Choice)
{
	FSideSearch Requested = SearchSide(RequestedSide(), ELaneCorner::Without);
	Trace.Append(MoveTemp(Requested.Trace));
	Choice.Chosen = MoveTemp(Requested.Chosen);
	Choice.FirstFree = MoveTemp(Requested.FirstFree);
	if (!bUpFromSource || !Choice.Chosen.IsEmpty()) { return; }
	FSideSearch Below = SearchSide(ELaneSide::Below, ELaneCorner::Without);
	Trace.Append(MoveTemp(Below.Trace));
	Choice.Chosen = MoveTemp(Below.Chosen);
	if (Choice.FirstFree.IsEmpty()) { Choice.FirstFree = MoveTemp(Below.FirstFree); }
}

void FRerouteLanePlanner::SearchWithCorners(FLaneChoice& Choice)
{
	if (!Choice.Chosen.IsEmpty() || !Request.bCornerAtReader || Request.KnotCount != 0) { return; }
	FSideSearch Cornered = SearchSide(RequestedSide(), ELaneCorner::With);
	Trace.Append(MoveTemp(Cornered.Trace));
	Choice.Chosen = MoveTemp(Cornered.Chosen);
	if (!bUpFromSource || !Choice.Chosen.IsEmpty()) { return; }
	FSideSearch CorneredBelow = SearchSide(ELaneSide::Below, ELaneCorner::With);
	Trace.Append(MoveTemp(CorneredBelow.Trace));
	Choice.Chosen = MoveTemp(CorneredBelow.Chosen);
}

void FRerouteLanePlanner::ConsiderOtherSide(FLaneChoice& Choice)
{
	if (!MayTryOtherSide()) { return; }
	FSideSearch Other = SearchSide(ELaneSide::Above, ELaneCorner::Without);
	Trace.Append(MoveTemp(Other.Trace));
	const ESidePick Pick = PickSide(Choice.Chosen, Other.Chosen);
	TraceSidePick(Choice.Chosen, Other.Chosen, Pick);
	if (Pick == ESidePick::Other) { Choice.Chosen = MoveTemp(Other.Chosen); }
}

bool FRerouteLanePlanner::MayTryOtherSide() const
{
	return Options.OtherSide != ELaneOtherSide::Off && !Request.bAbove && !bUpFromSource
		&& (Request.KnotCount == 0 || Options.OtherSide == ELaneOtherSide::FewerCrossings);
}

FRerouteLanePlanner::ESidePick FRerouteLanePlanner::PickSide(const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other) const
{
	if (Other.IsEmpty()) { return ESidePick::Requested; }
	if (Requested.IsEmpty()) { return ESidePick::Other; }
	if (Options.OtherSide == ELaneOtherSide::LessTravel)
	{
		const int32 PassedAbove = CountWiredPinsPassed(Request.SourcePin, ELaneSide::Above)
								+ CountWiredPinsPassed(Request.TargetPin, ELaneSide::Above);
		const int32 PassedBelow = CountWiredPinsPassed(Request.SourcePin, ELaneSide::Below)
								+ CountWiredPinsPassed(Request.TargetPin, ELaneSide::Below);
		const bool bTakeOther = PassedAbove <= PassedBelow && Travel(Other) < Travel(Requested);
		return bTakeOther ? ESidePick::Other : ESidePick::Requested;
	}
	const int32 Above = Crossings(Other);
	const int32 Below = Crossings(Requested);
	const bool bTakeOther = Above < Below || (Above == Below && Travel(Other) < Travel(Requested));
	return bTakeOther ? ESidePick::Other : ESidePick::Requested;
}

void FRerouteLanePlanner::TraceSidePick(const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other, const ESidePick Pick)
{
	if (Request.Trace == ELaneTrace::Off) { return; }
	const auto Describe = [this](const TArray<FVector2D>& Centres)
	{
		if (Centres.IsEmpty()) { return FString(TEXT("none")); }
		return FString::Printf(TEXT("row %.0f crossings %d travel %.0f"), Centres[0].Y, Crossings(Centres), Travel(Centres));
	};
	Trace.Add(
		FString::Printf(
			TEXT("Trace lane side: below %s; above %s; took %s"),
			*Describe(Requested),
			*Describe(Other),
			Pick == ESidePick::Other ? TEXT("above") : TEXT("below")
		)
	);
}

void FRerouteLanePlanner::KeepInsideRows(FLaneChoice& Choice) const
{
	const TArray<FVector2D>& Picked = !Choice.Chosen.IsEmpty() ? Choice.Chosen : Choice.FirstFree;
	if (!Request.Rows.IsSet() || !LeavesRows(Picked)) { return; }
	FLaneChoice Inside = FindInsideRows();
	if (Inside.Chosen.IsEmpty() && Inside.FirstFree.IsEmpty()) { return; }
	Choice = MoveTemp(Inside);
}

bool FRerouteLanePlanner::LeavesRows(const TArray<FVector2D>& Picked) const
{
	return Picked.IsEmpty() || Picked[0].Y < Request.Rows->X || Picked[0].Y > Request.Rows->Y
		|| AnyKnotInForeignBox(Picked);
}

FRerouteLanePlanner::FLaneChoice FRerouteLanePlanner::FindInsideRows() const
{
	const double Middle = 0.5 * (Source.Y + Target.Y);
	FInsideRowSearch Search;
	const double FirstY = FMath::CeilToDouble(Request.Rows->X / RowPitch) * RowPitch;
	const double LastY = Request.Rows->Y + ReadabilityEpsilon;
	for (int32 RowIndex = 0; SteppedRow(FirstY, RowPitch, RowIndex) <= LastY; ++RowIndex)
	{
		const double Y = SteppedRow(FirstY, RowPitch, RowIndex);
		if (DropDistanceAt(Y) == ELaneDistance::Beyond) { continue; }
		TryInsideRow(Y, FMath::Abs(Y - Middle), Search);
	}
	return MoveTemp(Search.Choice);
}

void FRerouteLanePlanner::TryInsideRow(const double Y, const double Distance, FInsideRowSearch& Search) const
{
	for (int32 Column = 0; Column < ColumnSteps; ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (PlannedRowAt(Y, Centres) == ELaneRow::Taken || AnyKnotOnObstacle(Centres) || AnyKnotInForeignBox(Centres))
		{
			continue;
		}
		if (Distance < Search.FreeDistance)
		{
			Search.FreeDistance = Distance;
			Search.Choice.FirstFree = Centres;
		}
		if (Distance < Search.ClearDistance && RouteIsClear(Centres))
		{
			Search.ClearDistance = Distance;
			Search.Choice.Chosen = MoveTemp(Centres);
			return;
		}
	}
}

void FRerouteLanePlanner::KeepOutOfForeignSlices(FLaneChoice& Choice) const
{
	const TArray<FVector2D>& Kept = !Choice.Chosen.IsEmpty() ? Choice.Chosen : Choice.FirstFree;
	if (Kept.IsEmpty() || !EntersForeignSlice(Kept)) { return; }
	const double MaximumTravel = TravelAt(Kept[0].Y) + 2.0 * Cell;
	const ELaneSide NearSide = Request.bAbove ? ELaneSide::Above : ELaneSide::Below;
	const ELaneSide FarSide = Request.bAbove ? ELaneSide::Below : ELaneSide::Above;
	FContainedSearch Search;
	SearchContainedSide(NearSide, MaximumTravel, Search);
	SearchContainedSide(FarSide, MaximumTravel, Search);
	if (!Search.Centres.IsEmpty()) { Choice.Chosen = MoveTemp(Search.Centres); }
}

void FRerouteLanePlanner::SearchContainedSide(const ELaneSide Side, const double MaximumTravel, FContainedSearch& Search) const
{
	const double Step = Side == ELaneSide::Above ? -RowPitch : RowPitch;
	const double StartY = Side == ELaneSide::Above
							? FMath::FloorToDouble(FMath::Min(Source.Y, Target.Y) / RowPitch) * RowPitch
							: FMath::CeilToDouble(FMath::Max(Source.Y, Target.Y) / RowPitch) * RowPitch;
	for (int32 LaneStep = 0; LaneStep < RowsFor(ContainedRows); ++LaneStep)
	{
		const double Y = StartY + Step * LaneStep;
		const double RowTravel = TravelAt(Y);
		if (RowTravel > MaximumTravel || DropDistanceAt(Y) == ELaneDistance::Beyond) { return; }
		if (Request.Rows.IsSet() && (Y < Request.Rows->X || Y > Request.Rows->Y)) { continue; }
		TOptional<TArray<FVector2D>> Centres = FirstContainedCentres(Y);
		if (!Centres.IsSet()) { continue; }
		if (RowTravel < Search.Travel)
		{
			Search.Travel = RowTravel;
			Search.Centres = MoveTemp(Centres.GetValue());
		}
		return;
	}
}

TOptional<TArray<FVector2D>> FRerouteLanePlanner::FirstContainedCentres(const double Y) const
{
	for (int32 Column = 0; Column < ColumnSteps; ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (!LaneIsFree(Y, Centres) || AnyKnotInForeignBox(Centres) || EntersForeignSlice(Centres)
			|| !RouteIsClear(Centres))
		{
			continue;
		}
		return Centres;
	}
	return {};
}

FLanePlan FRerouteLanePlanner::Finish(FLaneChoice Choice)
{
	FLanePlan Result;
	Result.Trace = MoveTemp(Trace);
	Result.Clearance = !Choice.Chosen.IsEmpty() ? ELaneClearance::Clear : ELaneClearance::Blocked;
	if (Choice.Chosen.IsEmpty())
	{
		if (Options.UnclearLane != EUnclearLane::Accept || Choice.FirstFree.IsEmpty()) { return Result; }
		Choice.Chosen = MoveTemp(Choice.FirstFree);
	}
	AddLane(Choice.Chosen);
	Result.Climb = ClimbOf(Choice.Chosen);
	Result.Centres = MoveTemp(Choice.Chosen);
	return Result;
}

TOptional<FLaneClimb> FRerouteLanePlanner::ClimbOf(const TArray<FVector2D>& Centres)
{
	if (!LaneEndsWithCorner(Centres)) { return {}; }
	const double LaneY = Centres[0].Y;
	const double CornerY = Centres.Last().Y;
	return FLaneClimb{ Centres.Last().X, FMath::Min(CornerY, LaneY), FMath::Max(CornerY, LaneY) };
}

FRerouteLanePlanner::FSideSearch FRerouteLanePlanner::SearchSide(const ELaneSide Side, const ELaneCorner Corner) const
{
	const FSideFrame Frame = MakeSideFrame(Side);
	FSideSearch Search;
	for (int32 LaneStep = 0;
		 LaneStep < Frame.RowSteps && Search.FreeLanes < Frame.FreeLanesTried && Search.Chosen.IsEmpty();
		 ++LaneStep)
	{
		const double Y = Frame.StartY + Frame.Step * LaneStep;
		if (Side == ELaneSide::Above && bUpFromSource && Y < Target.Y - ReadabilityEpsilon) { break; }
		if (DropDistanceAt(Y) == ELaneDistance::Beyond) { break; }
		++Search.RowsTried;
		const ERowFreedom Freedom = TryRowColumns(Y, Corner, Search);
		if (Corner == ELaneCorner::With && Request.bCornerInGutters && Search.Chosen.IsEmpty())
		{
			TryRowGutters(Y, Search);
		}
		Search.FreeLanes += Freedom == ERowFreedom::Free ? 1 : 0;
	}
	TraceSide(Side, Corner, Frame, Search);
	return Search;
}

FRerouteLanePlanner::FSideFrame FRerouteLanePlanner::MakeSideFrame(const ELaneSide Side) const
{
	FSideFrame Frame;
	Frame.Step = Side == ELaneSide::Above ? -RowPitch : RowPitch;
	const double AboveFrom = bUpFromSource ? Source.Y : FMath::Min(Source.Y, Target.Y);
	Frame.StartY = Side == ELaneSide::Above ? FMath::FloorToDouble(AboveFrom / RowPitch) * RowPitch
											: FMath::CeilToDouble(FMath::Max(Source.Y, Target.Y) / RowPitch) * RowPitch;
	Frame.RowSteps = Request.MaxDropCells > 0 ? RowsFor(Request.MaxDropCells) + 1 : RowsFor(MaximumLaneSteps);
	Frame.FreeLanesTried = RowsFor(LanesTried);
	return Frame;
}

FRerouteLanePlanner::ELaneDistance FRerouteLanePlanner::DropDistanceAt(const double Y) const
{
	if (Request.MaxDropCells <= 0) { return ELaneDistance::Within; }
	const double Outside = FMath::Max(FMath::Min(Source.Y, Target.Y) - Y, Y - FMath::Max(Source.Y, Target.Y));
	const double Limit = static_cast<double>(Request.MaxDropCells) * Cell + ReadabilityEpsilon;
	return Outside > Limit ? ELaneDistance::Beyond : ELaneDistance::Within;
}

FRerouteLanePlanner::ERowFreedom FRerouteLanePlanner::TryRowColumns(const double Y, const ELaneCorner Corner, FSideSearch& Search) const
{
	ERowFreedom Freedom = ERowFreedom::Taken;
	for (int32 Column = 0; Column < ColumnSteps && Search.Chosen.IsEmpty(); ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (!LaneIsFree(Y, Centres)) { continue; }
		if (Freedom == ERowFreedom::Taken) { Search.FreeRows += FString::Printf(TEXT(" %.0f"), Y); }
		Freedom = ERowFreedom::Free;
		if (Search.FirstFree.IsEmpty()) { Search.FirstFree = Centres; }
		TryRowCandidate(Y, MoveTemp(Centres), Corner, Search);
	}
	return Freedom;
}

void FRerouteLanePlanner::TryRowCandidate(
	const double Y, TArray<FVector2D> Centres, const ELaneCorner Corner, FSideSearch& Search
) const
{
	if (Corner == ELaneCorner::With)
	{
		FCornerAttempt Attempt = TryAddCorner(MoveTemp(Centres));
		if (Attempt.Centres.IsEmpty())
		{
			++Search.CornersRefused;
			TraceCornerRefusal(Y, Attempt.Refusal, Search);
			return;
		}
		Centres = MoveTemp(Attempt.Centres);
	}
	if (RouteIsClear(Centres))
	{
		Search.Chosen = MoveTemp(Centres);
		return;
	}
	++Search.RoutesNotClear;
	TraceBlockedRoute(Y, Centres, Search);
}

void FRerouteLanePlanner::TryRowGutters(const double Y, FSideSearch& Search) const
{
	const TArray<FVector2D> Spanned = ColumnsAt(Y);
	const double LastTriedX = LastXAt(Y, ColumnSteps - 1);
	int32 GuttersTried = 0;
	for (int32 Index = Spanned.Num() - 1; Index >= 0 && GuttersTried < GuttersPerRow && Search.Chosen.IsEmpty(); --Index)
	{
		const TOptional<double> X = GutterCornerX(Spanned, Index, LastTriedX);
		if (!X.IsSet()) { continue; }
		++GuttersTried;
		TArray<FVector2D> Centres = KnotCentres(X.GetValue(), Y);
		if (!LaneIsFree(Y, Centres)) { continue; }
		FCornerAttempt Attempt = TryAddCorner(MoveTemp(Centres));
		if (Attempt.Centres.IsEmpty())
		{
			++Search.CornersRefused;
			continue;
		}
		if (RouteIsClear(Attempt.Centres)) { Search.Chosen = MoveTemp(Attempt.Centres); }
		else
		{
			++Search.RoutesNotClear;
		}
	}
}

TOptional<double> FRerouteLanePlanner::GutterCornerX(
	const TConstArrayView<FVector2D> Spanned, const int32 Index, const double LastTriedX
) const
{
	const double GapLeft = Spanned[Index].Y;
	const double GapRight = Index + 1 < Spanned.Num() ? Spanned[Index + 1].X : Target.X;
	const double X = FMath::FloorToDouble((GapRight - KnotHalf.X - Microgrid) / Microgrid) * Microgrid;
	if (X - KnotHalf.X < GapLeft + Microgrid || X >= LastTriedX) { return {}; }
	return X;
}

FRerouteLanePlanner::FCornerAttempt FRerouteLanePlanner::TryAddCorner(TArray<FVector2D> Centres) const
{
	const FVector2D Corner(Centres.Last().X, Target.Y);
	if (Centres.Num() + 1 > Options.MaxKnots || FMath::Abs(Corner.Y - Centres.Last().Y) < RerouteKnotHeight + Microgrid)
	{
		return FCornerAttempt{ {}, TEXT("knot cap or short rise") };
	}
	TOptional<FString> OnObstacle = CornerOnObstacle(Corner);
	if (OnObstacle.IsSet()) { return FCornerAttempt{ {}, MoveTemp(OnObstacle.GetValue()) }; }
	if (PointInsideAnyBox(Corner, Request.ForeignBoxes) == EPointInBoxes::Inside)
	{
		return FCornerAttempt{ {}, TEXT("corner in a foreign box") };
	}
	if (CornerSharesClimb(Corner, Centres.Last().Y)) { return FCornerAttempt{ {}, TEXT("climb column shared") }; }
	Centres.Add(Corner);
	return FCornerAttempt{ MoveTemp(Centres), FString() };
}

TOptional<FString> FRerouteLanePlanner::CornerOnObstacle(const FVector2D& Corner) const
{
	const FBox2D Knot(Corner - KnotHalf, Corner + KnotHalf);
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (!Obstacle.Value.Intersect(Knot)) { continue; }
		return FString::Printf(
			TEXT("corner (%.0f,%.0f) on %s x %.0f..%.0f"),
			Corner.X,
			Corner.Y,
			*Obstacle.Key->GetName(),
			Obstacle.Value.Min.X,
			Obstacle.Value.Max.X
		);
	}
	return {};
}

bool FRerouteLanePlanner::CornerSharesClimb(const FVector2D& Corner, const double LaneY) const
{
	const double Top = FMath::Min(Corner.Y, LaneY);
	const double Bottom = FMath::Max(Corner.Y, LaneY);
	return Request.Climbs.ContainsByPredicate(
		[&](const FLaneClimb& Climb)
		{
			return FMath::Abs(Climb.X - Corner.X) < RerouteKnotWidth + Microgrid && Climb.Top <= Bottom
				&& Climb.Bottom >= Top;
		}
	);
}

void FRerouteLanePlanner::TraceCornerRefusal(const double Y, const FString& Refusal, FSideSearch& Search) const
{
	if (Request.Trace == ELaneTrace::Off || Search.CornersRefused > TracedCornerRefusals) { return; }
	Search.Trace.Add(FString::Printf(TEXT("Trace lane corner refused: row %.0f, %s"), Y, *Refusal));
}

void FRerouteLanePlanner::TraceBlockedRoute(const double Y, const TArray<FVector2D>& Centres, FSideSearch& Search) const
{
	if (Request.Trace == ELaneTrace::Off || Search.RoutesNotClear > TracedBlockedRoutes) { return; }
	Search.Trace.Add(FString::Printf(TEXT("Trace lane not clear: row %.0f, %s"), Y, *DescribeBlocker(Centres)));
}

FString FRerouteLanePlanner::DescribeBlocker(const TArray<FVector2D>& Centres) const
{
	const TArray<FVector2D> Rendered = CheckedPath(Centres);
	FString Blocker = TEXT("foreign component box");
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { continue; }
		for (int32 Index = 1; Index < Rendered.Num(); ++Index)
		{
			if (!SegmentIntersectsBoxInterior(Rendered[Index - 1], Rendered[Index], Obstacle.Value)) { continue; }
			Blocker = FString::Printf(
				TEXT("%s by leg (%.0f,%.0f)-(%.0f,%.0f)"),
				*Obstacle.Key->GetName(),
				Rendered[Index - 1].X,
				Rendered[Index - 1].Y,
				Rendered[Index].X,
				Rendered[Index].Y
			);
			break;
		}
	}
	return Blocker;
}

void FRerouteLanePlanner::TraceSide(const ELaneSide Side, const ELaneCorner Corner, const FSideFrame& Frame, FSideSearch& Search) const
{
	if (Request.Trace == ELaneTrace::Off) { return; }
	const FString ChosenText = Search.Chosen.IsEmpty() ? FString(TEXT("none"))
													   : FString::Printf(TEXT("row %.0f"), Search.Chosen[0].Y);
	Search.Trace.Add(
		FString::Printf(
			TEXT("Trace lane side %s corner %d: from %.0f, %d of %d rows tried, free rows%s, corners refused %d, routes not clear %d, chosen %s"),
			Side == ELaneSide::Above ? TEXT("above") : TEXT("below"),
			Corner == ELaneCorner::With ? 1 : 0,
			Frame.StartY,
			Search.RowsTried,
			Frame.RowSteps,
			Search.FreeRows.IsEmpty() ? TEXT(" none") : *Search.FreeRows,
			Search.CornersRefused,
			Search.RoutesNotClear,
			*ChosenText
		)
	);
}

TArray<FVector2D> FRerouteLanePlanner::ColumnsAt(const double Y) const
{
	const double BandTop = FMath::Min3(Y, Source.Y, Target.Y);
	const double BandBottom = FMath::Max3(Y, Source.Y, Target.Y);
	TArray<FVector2D> Merged;
	for (const FBox2D& Node : ColumnNodes)
	{
		if (Node.Max.Y <= BandTop || Node.Min.Y >= BandBottom) { continue; }
		if (!Merged.IsEmpty() && Node.Min.X <= Merged.Last().Y)
		{
			Merged.Last().Y = FMath::Max(Merged.Last().Y, Node.Max.X);
		}
		else
		{
			Merged.Add(FVector2D(Node.Min.X, Node.Max.X));
		}
	}
	return Merged;
}

TArray<FVector2D> FRerouteLanePlanner::KnotCentres(const double LastX, const double Y) const
{
	const TArray<double> Xs = Request.KnotCount > 0 ? SpreadKnotXs(LastX) : ColumnKnotXs(LastX, Y);
	TArray<FVector2D> Centres;
	for (const double X : Xs)
	{
		Centres.Add(FVector2D(X, Y));
	}
	return Centres;
}

TArray<double> FRerouteLanePlanner::SpreadKnotXs(const double LastX) const
{
	const int32 Count = Request.KnotCount;
	const double FirstX = Count == 1 ? LastX : FirstFreeX;
	TArray<double> Xs;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const double Alpha = Count == 1 ? 1.0 : static_cast<double>(Index) / static_cast<double>(Count - 1);
		Xs.Add(FMath::RoundToDouble(FMath::Lerp(FirstX, LastX, Alpha) / Microgrid) * Microgrid);
	}
	Xs.Last() = LastX;
	return Xs;
}

TArray<double> FRerouteLanePlanner::ColumnKnotXs(const double LastX, const double Y) const
{
	const double MinimumSpacing = RerouteKnotWidth + Microgrid;
	TArray<double> Xs;
	for (const double Edge : ColumnEdgesAt(Y))
	{
		const double X = FMath::RoundToDouble(Edge / Microgrid) * Microgrid;
		if (X + MinimumSpacing > LastX) { break; }
		if (!Xs.IsEmpty() && X < Xs.Last() + MinimumSpacing) { continue; }
		Xs.Add(X);
	}
	Xs.Add(LastX);
	return Xs;
}

TArray<double> FRerouteLanePlanner::ColumnEdgesAt(const double Y) const
{
	const TArray<FVector2D> Spanned = ColumnsAt(Y);
	TArray<double> Edges;
	for (const FVector2D& Column : Spanned)
	{
		Edges.Add(Column.X);
		if (Options.LaneEdges == ELaneEdges::Column) { Edges.Add(Column.Y); }
	}
	const int32 Room = Options.MaxKnots - 2;
	if (Options.LaneEdges == ELaneEdges::Column && Edges.Num() + 1 > Options.MaxKnots && Room >= 2)
	{
		Edges = SampledColumnEdges(Spanned, Room);
	}
	if (Edges.IsEmpty() || Edges.Num() + 1 > Options.MaxKnots)
	{
		const double Only = Edges.IsEmpty() ? FirstFreeX : Edges[0];
		Edges = { Only };
	}
	return Edges;
}

TArray<double> FRerouteLanePlanner::SampledColumnEdges(const TConstArrayView<FVector2D> Spanned, const int32 Room) const
{
	TArray<double> Edges = { Spanned[0].X };
	const int32 Count = Spanned.Num();
	for (int32 Index = 0; Index < FMath::Min(Count, Room); ++Index)
	{
		const int32 Column = Count <= Room ? Index : FMath::DivideAndRoundNearest(Index * (Count - 1), Room - 1);
		Edges.Add(Spanned[Column].Y);
	}
	return Edges;
}

double FRerouteLanePlanner::LastXAt(const double Y, const int32 Step) const
{
	if (Step < ExitSteps)
	{
		const TArray<FVector2D> Spanned = ColumnsAt(Y);
		for (int32 Index = Spanned.Num() - 1; Index >= 0; --Index)
		{
			if (Spanned[Index].Y < Target.X - Microgrid)
			{
				return FMath::RoundToDouble(Spanned[Index].Y / Microgrid) * Microgrid;
			}
		}
	}
	return Target.X - Microgrid * static_cast<double>(1 + 2 * FMath::Max(0, Step - ExitSteps));
}

int32 FRerouteLanePlanner::RowsFor(const int32 Cells) const { return LaneRowsForCells(Cells, Cell, Request.RowPitch); }

ELaneSide FRerouteLanePlanner::RequestedSide() const
{ return (Request.bAbove || bUpFromSource) ? ELaneSide::Above : ELaneSide::Below; }

FVector2D FRerouteLanePlanner::SpanOf(const TArray<FVector2D>& Centres) const
{
	const bool bRunOnly = bKnotRun && !Centres.IsEmpty();
	double Left = bRunOnly ? TNumericLimits<double>::Max() : FMath::Min(Source.X, Target.X);
	double Right = bRunOnly ? TNumericLimits<double>::Lowest() : FMath::Max(Source.X, Target.X);
	for (const FVector2D& Centre : Centres)
	{
		Left = FMath::Min(Left, Centre.X - KnotHalf.X);
		Right = FMath::Max(Right, Centre.X + KnotHalf.X);
	}
	return FVector2D(Left, Right);
}

TArray<FVector2D> FRerouteLanePlanner::LogicalPath(const TArray<FVector2D>& Centres) const
{
	TArray<FVector2D> Logical{ Source };
	Logical.Append(Centres);
	Logical.Add(Target);
	return Logical;
}

TArray<FVector2D> FRerouteLanePlanner::CheckedPath(const TArray<FVector2D>& Centres) const
{ return FK2RerouteRouter::BuildCheckPolyline(LogicalPath(Centres), Options.WireCheckShape); }

ELaneRow FRerouteLanePlanner::PlannedRowAt(const double Y, const TArray<FVector2D>& Centres) const
{
	if (!bKnotRun) { return LaneRowAt(Lanes, Y, SpanOf(Centres)); }
	return IsKnotRunTaken(Y, Centres) ? ELaneRow::Taken : ELaneRow::Free;
}

bool FRerouteLanePlanner::IsKnotRunTaken(const double Y, const TArray<FVector2D>& Centres) const
{
	FRunProbe Probe;
	Probe.Y = Y;
	Probe.Reach = KnotHalf.Y + Microgrid;
	Probe.Span = SpanOf(Centres);
	Probe.Path = CheckedPath(Centres);
	Probe.OwnRun = FBox2D(FVector2D(Probe.Span.X, Y - Probe.Reach), FVector2D(Probe.Span.Y, Y + Probe.Reach));
	for (const FRerouteLane& Lane : Lanes)
	{
		if (FMath::IsNearlyEqual(Lane.Y, Y) && LaneBlocksRun(Lane, Probe)) { return true; }
	}
	return false;
}

bool FRerouteLanePlanner::LaneBlocksRun(const FRerouteLane& Lane, const FRunProbe& Probe) const
{
	if (Lane.Right + Cell > Probe.Span.X && Lane.Left - Cell < Probe.Span.Y) { return true; }
	const FBox2D LaneRun(FVector2D(Lane.Left, Probe.Y - Probe.Reach), FVector2D(Lane.Right, Probe.Y + Probe.Reach));
	if (SegmentsContactWithBoxInterior(Probe.Path, LaneRun) == EPolylineBoxContact::EntersInterior) { return true; }
	if (Lane.Path.IsEmpty()) { return false; }
	if (SegmentsContactWithBoxInterior(Lane.Path, Probe.OwnRun) == EPolylineBoxContact::EntersInterior) { return true; }
	const TPair<FBox2D, TArray<FVector2D>> Other(PolylineBounds(Lane.Path), Lane.Path);
	return CountPolylineCrossings(Probe.Path, TConstArrayView<TPair<FBox2D, TArray<FVector2D>>>(&Other, 1)) > 0;
}

bool FRerouteLanePlanner::LaneIsFree(const double Y, const TArray<FVector2D>& Centres) const
{
	if (RowBesideObstacles(Obstacles, Y, NodeSpanFor(Centres), Cell) == ELaneRow::Taken) { return false; }
	return PlannedRowAt(Y, Centres) == ELaneRow::Free;
}

FVector2D FRerouteLanePlanner::NodeSpanFor(const TArray<FVector2D>& Centres) const
{
	if (!Request.bClearUnderReroutesOnly || Centres.IsEmpty()) { return SpanOf(Centres); }
	return FVector2D(Centres[0].X - KnotHalf.X - Cell, Centres.Last().X + KnotHalf.X + Cell);
}

bool FRerouteLanePlanner::RouteIsClear(const TArray<FVector2D>& Centres) const
{
	const TArray<FVector2D> Rendered = CheckedPath(Centres);
	const FBoundedPolyline Checked = MakeBoundedPolyline(Rendered);
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { continue; }
		if (BoundedPolylineContact(Checked, Obstacle.Value) == EPolylineBoxContact::EntersInterior) { return false; }
	}
	return !Request.ForeignComponentBoxes.ContainsByPredicate(
		[&Checked](const FBox2D& Box)
		{ return BoundedPolylineContact(Checked, Box) == EPolylineBoxContact::EntersInterior; }
	);
}

bool FRerouteLanePlanner::EntersForeignSlice(const TArray<FVector2D>& Centres) const
{
	return SliceBoxesContact(LogicalPath(Centres), Request.SliceForeignBoxes, Options.WireCheckShape)
		== EPolylineBoxContact::EntersInterior;
}

bool FRerouteLanePlanner::KnotOnObstacle(const FVector2D& Centre) const
{
	const FBox2D Knot(Centre - KnotHalf, Centre + KnotHalf);
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (Obstacle.Value.Intersect(Knot)) { return true; }
	}
	return false;
}

bool FRerouteLanePlanner::AnyKnotOnObstacle(const TArray<FVector2D>& Centres) const
{
	return Centres.ContainsByPredicate([this](const FVector2D& Centre) { return KnotOnObstacle(Centre); });
}

bool FRerouteLanePlanner::AnyKnotInForeignBox(const TArray<FVector2D>& Centres) const
{
	return Centres.ContainsByPredicate(
		[this](const FVector2D& Centre)
		{ return PointInsideAnyBox(Centre, Request.ForeignBoxes) == EPointInBoxes::Inside; }
	);
}

bool FRerouteLanePlanner::AnyKnotOnObstacleOrForeignBox(const TArray<FVector2D>& Centres) const
{
	return Centres.ContainsByPredicate(
		[this](const FVector2D& Centre)
		{ return KnotOnObstacle(Centre) || PointInsideAnyBox(Centre, Request.ForeignBoxes) == EPointInBoxes::Inside; }
	);
}

double FRerouteLanePlanner::TravelAt(const double Y) const
{ return FMath::Abs(Y - Source.Y) + FMath::Abs(Y - Target.Y); }

double FRerouteLanePlanner::Travel(const TArray<FVector2D>& Centres) const
{ return FMath::Abs(Centres[0].Y - Source.Y) + FMath::Abs(Centres[0].Y - Target.Y); }

int32 FRerouteLanePlanner::Crossings(const TArray<FVector2D>& Centres) const
{ return CountPolylineCrossings(CheckedPath(Centres), Request.OtherWires); }

void FRerouteLanePlanner::AddLane(const TArray<FVector2D>& Centres)
{
	const FVector2D Span = SpanOf(Centres);
	Lanes.Add(FRerouteLane{ Centres[0].Y, Span.X, Span.Y, bKnotRun ? CheckedPath(Centres) : TArray<FVector2D>() });
}

[[nodiscard]]
FLanePlan PlanRerouteLane(
	const FLaneRequest& Request,
	const TMap<UEdGraphNode*, FBox2D>& Obstacles,
	TArray<FRerouteLane>& Lanes,
	const FLanePlanOptions& Options
)
{ return FRerouteLanePlanner(Request, Obstacles, Lanes, Options).Plan(); }

[[nodiscard]]
TPair<FBox2D, TArray<FVector2D>> MakeCheckedWire(TArray<FVector2D> Drawn)
{
	const FBox2D Bounds = PolylineBounds(Drawn);
	return TPair<FBox2D, TArray<FVector2D>>(Bounds, MoveTemp(Drawn));
}

void FAuthoredLaneChainPlacer::PlaceChain(const FAuthoredLaneChain& Chain)
{
	const TOptional<FLaneRequest> Request = MakeRequest(Chain);
	if (!Request.IsSet()) { return; }
	const FLanePlan ChainLane = PlanRerouteLane(*Request, Inputs.Obstacles, Outputs.Lanes, ChainLaneOptions(Chain));
	if (ChainLane.Centres.Num() != Chain.Knots.Num()) { return; }
	RecordChainWire(*Request, ChainLane.Centres);
	ReportUnclearLane(Chain, ChainLane.Clearance);
	PlaceKnots(Chain, ChainLane.Centres);
}

TOptional<FLaneRequest> FAuthoredLaneChainPlacer::MakeRequest(const FAuthoredLaneChain& Chain)
{
	const TOptional<FVector2D> Source = RecordedPinAnchor(Chain.OutputPin);
	if (!Source.IsSet()) { return {}; }
	const TOptional<FVector2D> Target = RecordedPinAnchor(Chain.InputPin);
	if (!Target.IsSet()) { return {}; }
	FLaneRequest Request;
	Request.Key = Chain.Key;
	Request.Source = *Source;
	Request.Target = *Target;
	Request.SourceNode = Chain.OutputPin->GetOwningNodeUnchecked();
	Request.TargetNode = Chain.InputPin->GetOwningNodeUnchecked();
	Request.bAbove = Chain.InputPin->PinName == UEdGraphSchema_K2::PN_Self;
	Request.KnotCount = Chain.Knots.Num();
	AddCommentAndSliceLimits(Request);
	AddOtherWires(Request);
	return MoveTemp(Request);
}

TOptional<FVector2D> FAuthoredLaneChainPlacer::RecordedPinAnchor(const UEdGraphPin* Pin) const
{
	const FVector2D* Position = Inputs.Positions.Find(Pin->GetOwningNodeUnchecked());
	const FAdapterPinRecord* Record = Inputs.PinRecords.Find(Pin);
	if (Position == nullptr || Record == nullptr) { return {}; }
	return *Position + Record->Offset;
}

void FAuthoredLaneChainPlacer::AddCommentAndSliceLimits(FLaneRequest& Request) const
{
	const TArray<const UEdGraphNode*> Ends{ Request.SourceNode, Request.TargetNode };
	if (const FKnotNetBand* Band = FindKnotNetBand(Inputs.Bands, Ends))
	{
		Request.Rows = FVector2D(Band->Top, Band->Bottom);
		Request.ForeignBoxes = ForeignCommentBoxes(Inputs.Bands, Ends, *Band);
	}
	Request.SliceForeignBoxes = ForeignSliceBoxes(Inputs.SliceBoxes, Ends);
}

void FAuthoredLaneChainPlacer::AddOtherWires(FLaneRequest& Request)
{
	if (!ComparesOtherWires()) { return; }
	PlacedChainEnds.Emplace(Request.Source, Request.Target);
	for (const TPair<FBox2D, TArray<FVector2D>>& Wire : *Inputs.OtherWires)
	{
		if (!IsChainPath(Wire.Value)) { Request.OtherWires.Add(Wire); }
	}
	Request.OtherWires.Append(PlacedChainWires);
}

bool FAuthoredLaneChainPlacer::IsChainPath(const TArray<FVector2D>& Path) const
{
	if (Path.IsEmpty()) { return false; }
	return PlacedChainEnds.ContainsByPredicate(
		[&Path](const TPair<FVector2D, FVector2D>& Ends)
		{ return Path[0].Equals(Ends.Key, 1.0) && Path.Last().Equals(Ends.Value, 1.0); }
	);
}

FLanePlanOptions FAuthoredLaneChainPlacer::ChainLaneOptions(const FAuthoredLaneChain& Chain) const
{
	FLanePlanOptions Options;
	Options.Cell = Inputs.Cell;
	Options.Microgrid = Inputs.Microgrid;
	Options.LaneEdges = ELaneEdges::Ordinary;
	Options.MaxKnots = Chain.Knots.Num();
	Options.UnclearLane = EUnclearLane::Accept;
	Options.OtherSide = ComparesOtherWires() ? ELaneOtherSide::FewerCrossings : ELaneOtherSide::Off;
	Options.WireCheckShape = Inputs.WireCheckShape;
	return Options;
}

void FAuthoredLaneChainPlacer::RecordChainWire(const FLaneRequest& Request, const TArray<FVector2D>& Centres)
{
	if (!ComparesOtherWires()) { return; }
	TArray<FVector2D> Logical{ Request.Source };
	Logical.Append(Centres);
	Logical.Add(Request.Target);
	PlacedChainWires.Add(MakeCheckedWire(FK2RerouteRouter::BuildCheckPolyline(Logical, Inputs.WireCheckShape)));
}

void FAuthoredLaneChainPlacer::ReportUnclearLane(const FAuthoredLaneChain& Chain, const ELaneClearance Clearance) const
{
	if (Clearance == ELaneClearance::Clear) { return; }
	Outputs.Diagnostics.Add(
		FString::Printf(TEXT("Reroute lane for '%s' passes under a node; no clear lane was found nearby."), *Chain.Key)
	);
}

void FAuthoredLaneChainPlacer::PlaceKnots(const FAuthoredLaneChain& Chain, const TArray<FVector2D>& Centres)
{
	const FVector2D KnotHalf(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	for (int32 Index = 0; Index < Chain.Knots.Num(); ++Index)
	{
		const FVector2D TopLeft = Centres[Index] - KnotHalf;
		Placed.Add(Chain.Knots[Index], FVector2D(FMath::RoundToDouble(TopLeft.X), FMath::RoundToDouble(TopLeft.Y)));
	}
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredLaneChains(
	const FAuthoredLaneChainInputs& Inputs, const FAuthoredLaneChainOutputs& Outputs
)
{ return FAuthoredLaneChainPlacer(Inputs, Outputs).Place(); }

FAuthoredKnotChains::FAuthoredKnotChains(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& InPinRecords,
	const TMap<UEdGraphNode*, FVector2D>& InPositions
)
	: PinRecords(InPinRecords)
	, Positions(InPositions)
{
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		NodeRecords.Add(Node.Node, &Node);
		if (Node.Node != nullptr && Node.Node->IsA<UK2Node_Knot>()) { Knots.Add(Node.Node); }
	}
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		IndexEdge(Edge);
	}
	for (TPair<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>& Pair : IncomingEdges)
	{
		Pair.Value.Sort([](const FAdapterEdgeRecord& Left, const FAdapterEdgeRecord& Right)
						{ return Left.Key < Right.Key; });
	}
}

void FAuthoredKnotChains::IndexEdge(const FAdapterEdgeRecord& Edge)
{
	UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
	UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	if (IsKnot(Source)) { OutgoingEdges.FindOrAdd(Source).Add(&Edge); }
	if (IsKnot(Target)) { IncomingEdges.FindOrAdd(Target).Add(&Edge); }
	if (IsKnot(Source) && IsKnot(Target))
	{
		KnotSuccessors.FindOrAdd(Source).AddUnique(Target);
		KnotPredecessors.FindOrAdd(Target).AddUnique(Source);
	}
}

FString FAuthoredKnotChains::StableKeyOf(const UEdGraphNode& Node) const
{
	const FAdapterNodeRecord* const* Record = NodeRecords.Find(&Node);
	return Record != nullptr ? (*Record)->Key : Node.GetName();
}

bool FAuthoredKnotChains::IsStablyBefore(const UEdGraphNode& Left, const UEdGraphNode& Right) const
{ return StableKeyOf(Left) < StableKeyOf(Right); }

bool FAuthoredKnotChains::IsReaderEdge(const FAdapterEdgeRecord& Edge) const
{
	UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	return Target != nullptr && !IsKnot(Target);
}

TOptional<double> FAuthoredKnotChains::PinX(const UEdGraphPin* Pin) const
{
	if (Pin == nullptr) { return {}; }
	const FVector2D* Position = Positions.Find(Pin->GetOwningNodeUnchecked());
	const FAdapterPinRecord* Record = PinRecords.Find(Pin);
	if (Position == nullptr || Record == nullptr) { return {}; }
	return Position->X + Record->Offset.X;
}

TOptional<double> FAuthoredKnotChains::RightmostOutputPinX(const UEdGraphNode& Node, const double NodeX) const
{
	TOptional<double> Rightmost;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
		if (const FAdapterPinRecord* Record = PinRecords.Find(Pin))
		{
			const double X = NodeX + Record->Offset.X;
			Rightmost = FMath::Max(Rightmost.Get(X), X);
		}
	}
	return Rightmost;
}

TOptional<double> FAuthoredKnotChains::RightEdgeX(const UEdGraphNode& Node, const double NodeX) const
{
	const FAdapterNodeRecord* const* Record = NodeRecords.Find(&Node);
	if (Record == nullptr) { return {}; }
	return NodeX + (*Record)->Size.X;
}

TOptional<double> FAuthoredKnotChains::OutputColumnX(const UEdGraphNode& Node) const
{
	const FVector2D* Position = Positions.Find(&Node);
	if (Position == nullptr) { return {}; }
	const TOptional<double> PinColumn = RightmostOutputPinX(Node, Position->X);
	return PinColumn.IsSet() ? PinColumn : RightEdgeX(Node, Position->X);
}

TArray<const FAdapterEdgeRecord*> FAuthoredKnotChains::ReaderEdges(UEdGraphNode& Knot) const
{
	const TArray<const FAdapterEdgeRecord*>* KnotEdges = OutgoingEdges.Find(&Knot);
	if (KnotEdges == nullptr) { return {}; }
	return KnotEdges->FilterByPredicate([this](const FAdapterEdgeRecord* Edge) { return IsReaderEdge(*Edge); });
}

TOptional<double> FAuthoredKnotChains::LeftmostReaderInputX(UEdGraphNode& Knot) const
{
	TOptional<double> Leftmost;
	for (const FAdapterEdgeRecord* Edge : ReaderEdges(Knot))
	{
		const TOptional<double> X = PinX(Edge->InputPin);
		if (X.IsSet()) { Leftmost = FMath::Min(Leftmost.Get(*X), *X); }
	}
	return Leftmost;
}

TOptional<double> FAuthoredKnotChains::RightmostReaderOutputX(UEdGraphNode& Knot) const
{
	TOptional<double> Rightmost;
	for (const FAdapterEdgeRecord* Edge : ReaderEdges(Knot))
	{
		const TOptional<double> X = OutputColumnX(*Edge->InputPin->GetOwningNodeUnchecked());
		if (X.IsSet()) { Rightmost = FMath::Max(Rightmost.Get(*X), *X); }
	}
	return Rightmost;
}

TOptional<double> FAuthoredKnotChains::SourceOutputX(UEdGraphNode& Knot) const
{
	const TArray<const FAdapterEdgeRecord*>* Incoming = IncomingEdges.Find(&Knot);
	if (Incoming == nullptr) { return {}; }
	for (const FAdapterEdgeRecord* Edge : *Incoming)
	{
		UEdGraphNode* Source = Edge->OutputPin != nullptr ? Edge->OutputPin->GetOwningNodeUnchecked() : nullptr;
		if (Source == nullptr || IsKnot(Source)) { continue; }
		const TOptional<double> X = PinX(Edge->OutputPin);
		if (X.IsSet()) { return X; }
	}
	return {};
}

TArray<UEdGraphNode*> FAuthoredKnotChains::ChainStarts() const
{
	TArray<UEdGraphNode*> Starts;
	for (UEdGraphNode* Knot : Knots)
	{
		if (!KnotPredecessors.Contains(Knot)) { Starts.Add(Knot); }
	}
	Starts.Sort([this](const UEdGraphNode& Left, const UEdGraphNode& Right) { return IsStablyBefore(Left, Right); });
	return Starts;
}

UEdGraphNode* FAuthoredKnotChains::SoleNextKnot(UEdGraphNode& Knot) const
{
	const TArray<UEdGraphNode*>* Successors = KnotSuccessors.Find(&Knot);
	if (Successors == nullptr || Successors->Num() != 1) { return nullptr; }
	UEdGraphNode* Next = (*Successors)[0];
	const TArray<UEdGraphNode*>* NextPredecessors = KnotPredecessors.Find(Next);
	if (NextPredecessors == nullptr || NextPredecessors->Num() != 1) { return nullptr; }
	return Next;
}

TArray<UEdGraphNode*> FAuthoredKnotChains::WalkChain(UEdGraphNode& Start, TSet<UEdGraphNode*>& Visited) const
{
	TArray<UEdGraphNode*> Chain;
	for (UEdGraphNode* Current = &Start; Current != nullptr && !Visited.Contains(Current); Current = SoleNextKnot(*Current))
	{
		Visited.Add(Current);
		Chain.Add(Current);
	}
	return Chain;
}

bool FAuthoredKnotChains::HasReaderBeforeLastKnot(const TConstArrayView<UEdGraphNode*> Chain) const
{
	for (int32 Index = 0; Index + 1 < Chain.Num(); ++Index)
	{
		if (LeftmostReaderInputX(*Chain[Index]).IsSet()) { return true; }
	}
	return false;
}

TArray<FAuthoredKnotChains::FKnotAnchor> FAuthoredKnotChains::BranchingAnchors(const TConstArrayView<UEdGraphNode*> Chain) const
{
	TArray<FKnotAnchor> Anchors;
	if (const TOptional<double> X = LeftmostReaderInputX(*Chain[0])) { Anchors.Add({ Chain[0], *X, EGPD_Output }); }
	for (int32 Index = 1; Index < Chain.Num(); ++Index)
	{
		if (const TOptional<double> X = RightmostReaderOutputX(*Chain[Index - 1]))
		{
			Anchors.Add({ Chain[Index], *X, EGPD_Output });
		}
	}
	return Anchors;
}

TArray<FAuthoredKnotChains::FKnotAnchor> FAuthoredKnotChains::PassThroughAnchors(const TConstArrayView<UEdGraphNode*> Chain) const
{
	TArray<FKnotAnchor> Anchors;
	if (Chain.Num() > 1)
	{
		if (const TOptional<double> X = SourceOutputX(*Chain[0])) { Anchors.Add({ Chain[0], *X, EGPD_Input }); }
	}
	if (const TOptional<double> X = LeftmostReaderInputX(*Chain.Last()))
	{
		Anchors.Add({ Chain.Last(), *X, EGPD_Output });
	}
	return Anchors;
}

double FAuthoredKnotChains::KnotPinOffsetX(const UEdGraphNode& Knot, const EEdGraphPinDirection Direction) const
{
	for (const UEdGraphPin* Pin : Knot.Pins)
	{
		if (Pin == nullptr || Pin->Direction != Direction) { continue; }
		if (const FAdapterPinRecord* Record = PinRecords.Find(Pin)) { return Record->Offset.X; }
	}
	return RerouteKnotWidth * 0.5;
}

void FAuthoredKnotChains::AddAlignedPosition(const FKnotAnchor& Anchor, TMap<UEdGraphNode*, FVector2D>& Moved) const
{
	const FVector2D* Position = Positions.Find(Anchor.Knot);
	if (Position == nullptr) { return; }
	const double KnotX = Anchor.PinX - KnotPinOffsetX(*Anchor.Knot, Anchor.KnotPin);
	const FVector2D Aligned(static_cast<double>(FMath::RoundToInt(KnotX)), Position->Y);
	if (!Position->Equals(Aligned, ReadabilityEpsilon)) { Moved.Add(Anchor.Knot, Aligned); }
}

TMap<UEdGraphNode*, FVector2D> FAuthoredKnotChains::AlignToReaderColumns() const
{
	TMap<UEdGraphNode*, FVector2D> Moved;
	TSet<UEdGraphNode*> Visited;
	for (UEdGraphNode* Start : ChainStarts())
	{
		const TArray<UEdGraphNode*> Chain = WalkChain(*Start, Visited);
		if (Chain.IsEmpty()) { continue; }
		const TArray<FKnotAnchor> Anchors = HasReaderBeforeLastKnot(Chain) ? BranchingAnchors(Chain)
																		   : PassThroughAnchors(Chain);
		for (const FKnotAnchor& Anchor : Anchors)
		{
			AddAlignedPosition(Anchor, Moved);
		}
	}
	return Moved;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> BuildAuthoredRerouteColumnAlignments(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{ return FAuthoredKnotChains(Nodes, Edges, PinRecords, Positions).AlignToReaderColumns(); }

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::Place()
{
	BuildNets();
	for (UEdGraphNode* Root : Roots)
	{
		PlaceNet(Root);
	}
	return MoveTemp(Moved);
}

void FAuthoredKnotNetPlacer::BuildNets()
{
	AddNetKnots();
	JoinLinkedKnots();
	GroupKnotsIntoNets();
	MeasureNetEnds();
	SortRoots();
	CollectNetWires();
}

bool FAuthoredKnotNetPlacer::IsNetKnot(UEdGraphNode* Node) const
{
	return Node != nullptr && Node->IsA<UK2Node_Knot>() && Inputs.Positions.Contains(Node)
		&& !Inputs.Excluded.Contains(Node);
}

UEdGraphNode* FAuthoredKnotNetPlacer::FindRoot(UEdGraphNode* Node) const
{
	while (Parent.FindChecked(Node) != Node)
	{
		Node = Parent.FindChecked(Node);
	}
	return Node;
}

void FAuthoredKnotNetPlacer::AddNetKnots()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		for (UEdGraphNode* Node : { Edge.OutputPin->GetOwningNodeUnchecked(), Edge.InputPin->GetOwningNodeUnchecked() })
		{
			if (IsNetKnot(Node) && !Parent.Contains(Node)) { Parent.Add(Node, Node); }
		}
	}
}

void FAuthoredKnotNetPlacer::JoinLinkedKnots()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		if (!IsNetKnot(Source) || !IsNetKnot(Target)) { continue; }
		UEdGraphNode* A = FindRoot(Source);
		UEdGraphNode* B = FindRoot(Target);
		if (A == B) { continue; }
		if (A->GetName() < B->GetName()) { Parent[B] = A; }
		else
		{
			Parent[A] = B;
		}
	}
}

void FAuthoredKnotNetPlacer::GroupKnotsIntoNets()
{
	for (const TPair<UEdGraphNode*, UEdGraphNode*>& Entry : Parent)
	{
		FAuthoredKnotNet& Net = Nets.FindOrAdd(FindRoot(Entry.Key));
		Net.Knots.Add(Entry.Key);
		const FVector2D& Position = Inputs.Positions.FindChecked(Entry.Key);
		Net.Left = FMath::Min(Net.Left, Position.X);
		Net.Right = FMath::Max(Net.Right, Position.X + RerouteKnotWidth);
	}
}

void FAuthoredKnotNetPlacer::MeasureNetEnds()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		const bool bSourceKnot = Parent.Contains(Source);
		const bool bTargetKnot = Parent.Contains(Target);
		if (bSourceKnot == bTargetKnot) { continue; }
		UEdGraphPin* Pin = bSourceKnot ? Edge.InputPin : Edge.OutputPin;
		UEdGraphNode* Owner = Pin->GetOwningNodeUnchecked();
		const FVector2D* Position = Inputs.Positions.Find(Owner);
		const FAdapterPinRecord* Record = Inputs.PinRecords.Find(Pin);
		FAuthoredKnotNet& Net = Nets.FindChecked(FindRoot(bSourceKnot ? Source : Target));
		if (bSourceKnot)
		{
			Net.bHasTarget = true;
			Net.bAllTargetsSelf &= Pin->PinName == UEdGraphSchema_K2::PN_Self;
		}
		if (Position == nullptr || Record == nullptr) { continue; }
		Net.Ends.AddUnique(Owner);
		const FVector2D Anchor = *Position + Record->Offset;
		if (bSourceKnot)
		{
			++Net.TargetCount;
			Net.TargetPinY = Anchor.Y;
		}
		else
		{
			Net.SourcePinX = FMath::Max(Net.SourcePinX, Anchor.X);
		}
		Net.Left = FMath::Min(Net.Left, Anchor.X);
		Net.Right = FMath::Max(Net.Right, Anchor.X);
		Net.PinBottom = FMath::Max(Net.PinBottom, Anchor.Y);
		Net.PinTop = FMath::Min(Net.PinTop, Anchor.Y);
	}
}

void FAuthoredKnotNetPlacer::SortRoots()
{
	Nets.GetKeys(Roots);
	Roots.Sort([](const UEdGraphNode& A, const UEdGraphNode& B) { return A.GetName() < B.GetName(); });
}

void FAuthoredKnotNetPlacer::CollectNetWires()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Knot = Parent.Contains(Source) ? Source : (Parent.Contains(Target) ? Target : nullptr);
		if (Knot != nullptr) { NetEdges.FindOrAdd(FindRoot(Knot)).Add(&Edge); }
	}
}

void FAuthoredKnotNetPlacer::PlaceNet(UEdGraphNode* Root)
{
	const FAuthoredKnotNet& Net = Nets.FindChecked(Root);
	if (Net.PinBottom == TNumericLimits<double>::Lowest()) { return; }
	FAuthoredKnotNetSearch Search = StartSearch(Net, NetEdges.FindChecked(Root));
	TryStraightRow(Search);
	TryRowsBetweenPins(Search);
	TryLanes(Search, Search.StartY, Search.Step);
	TryOtherSide(Search);
	KeepInsideCommentBand(Search);
	KeepOutOfForeignSlices(Search);
	Commit(Search);
}

FAuthoredKnotNetSearch FAuthoredKnotNetPlacer::StartSearch(
	const FAuthoredKnotNet& Net, const TArray<const FAdapterEdgeRecord*>& Wires
) const
{
	const double Cell = Inputs.Cell;
	FAuthoredKnotNetSearch Search(Net, Wires);
	Search.bAbove = Net.bHasTarget && Net.bAllTargetsSelf;
	Search.Step = Search.bAbove ? -Cell : Cell;
	Search.StartY = Search.bAbove ? FMath::FloorToDouble(Net.PinTop / Cell) * Cell
								  : FMath::CeilToDouble(Net.PinBottom / Cell) * Cell;
	Search.Band = FindKnotNetBand(Inputs.Bands, Net.Ends);
	Search.ForeignBoxes = Search.Band != nullptr ? ForeignCommentBoxes(Inputs.Bands, Net.Ends, *Search.Band)
												 : TArray<FBox2D>();
	Search.BestDefects = Inputs.CurrentPositions == ECurrentPositions::Ignore || Search.Band != nullptr
						   ? TNumericLimits<int32>::Max()
						   : CountDefects(Search, FAuthoredKnotPlacement()) + 1;
	Search.bExecNet =
		Wires.ContainsByPredicate([](const FAdapterEdgeRecord* Edge) { return IsExecutionPin(*Edge->OutputPin); });
	return Search;
}

void FAuthoredKnotNetPlacer::TryStraightRow(FAuthoredKnotNetSearch& Search) const
{
	if (Search.Net.TargetCount != 1) { return; }
	FAuthoredKnotPlacement Straight = AtRow(Search.Net, Search.Net.TargetPinY);
	for (TPair<UEdGraphNode*, FVector2D>& Knot : Straight)
	{
		NudgeKnotOffObstacles(Search.Net, Knot.Value);
	}
	OfferRow(Search, Search.Net.TargetPinY, MoveTemp(Straight));
}

void FAuthoredKnotNetPlacer::NudgeKnotOffObstacles(const FAuthoredKnotNet& Net, FVector2D& KnotTopLeft) const
{
	for (int32 Pass = 0; Pass < StraightKnotNudges; ++Pass)
	{
		const FBox2D KnotBox(KnotTopLeft, KnotTopLeft + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
		const TPair<UEdGraphNode*, FBox2D>* Hit = nullptr;
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			if (Obstacle.Value.Intersect(KnotBox)) { Hit = &Obstacle; }
		}
		if (Hit == nullptr) { return; }
		const double Left = Hit->Value.Min.X - RerouteKnotWidth - StraightKnotGap;
		KnotTopLeft.X = Left >= Net.SourcePinX ? Left : Hit->Value.Max.X + StraightKnotGap;
	}
}

void FAuthoredKnotNetPlacer::TryRowsBetweenPins(FAuthoredKnotNetSearch& Search) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	if (!bBetweenRows || Net.TargetCount <= 1 || Net.PinBottom - Net.PinTop <= Cell) { return; }
	const double Clearance = Cell * 0.5;
	const double TopY = FMath::CeilToDouble((Net.PinTop + Clearance) / Cell) * Cell;
	const double BottomY = FMath::FloorToDouble((Net.PinBottom - Clearance) / Cell) * Cell;
	const double FirstY = Search.bAbove ? TopY : BottomY;
	const double StepY = Search.bAbove ? Cell : -Cell;
	for (int32 RowIndex = 0; Search.BestDefects > 0; ++RowIndex)
	{
		const double Y = SteppedRow(FirstY, StepY, RowIndex);
		if (Y < TopY || Y > BottomY) { break; }
		if (NetRowAt(Net, Y, Clearance) == ELaneRow::Taken) { continue; }
		OfferRow(Search, Y, AtRow(Net, Y));
	}
}

void FAuthoredKnotNetPlacer::TryLanes(FAuthoredKnotNetSearch& Search, const double FirstY, const double LaneStepY) const
{
	int32 FreeLanes = 0;
	for (int32 LaneStep = 0; LaneStep < MaximumLaneSteps && FreeLanes < LanesTried && Search.BestDefects > 0; ++LaneStep)
	{
		const double Y = FirstY + LaneStepY * LaneStep;
		if (NetRowAt(Search.Net, Y, Inputs.Cell) == ELaneRow::Taken) { continue; }
		++FreeLanes;
		OfferRow(Search, Y, AtRow(Search.Net, Y));
	}
}

void FAuthoredKnotNetPlacer::TryOtherSide(FAuthoredKnotNetSearch& Search) const
{
	if (!bTryOtherSide || Search.bExecNet || Search.BestDefects <= 0) { return; }
	const double Cell = Inputs.Cell;
	const FAuthoredKnotNet& Net = Search.Net;
	TryLanes(
		Search,
		Search.bAbove ? FMath::CeilToDouble(Net.PinBottom / Cell) * Cell : FMath::FloorToDouble(Net.PinTop / Cell) * Cell,
		-Search.Step
	);
}

void FAuthoredKnotNetPlacer::OfferRow(FAuthoredKnotNetSearch& Search, const double Y, FAuthoredKnotPlacement Placement) const
{
	const int32 Defects = CountDefects(Search, Placement);
	if (Defects >= Search.BestDefects) { return; }
	Search.BestDefects = Defects;
	Search.BestY = Y;
	Search.Best = MoveTemp(Placement);
}

void FAuthoredKnotNetPlacer::KeepInsideCommentBand(FAuthoredKnotNetSearch& Search) const
{
	if (Search.Band == nullptr) { return; }
	if (!Search.BestY.IsSet() || LeavesBand(Search, Search.Best)) { ChooseBandRow(Search); }
	if (Inputs.CurrentPositions == ECurrentPositions::Ignore) { return; }
	const FAuthoredKnotPlacement Current = CurrentPlacement(Search.Net);
	if (!LeavesBand(Search, Current) && CountDefects(Search, Current) <= CountDefects(Search, Search.Best))
	{
		Search.BestY.Reset();
	}
}

void FAuthoredKnotNetPlacer::ChooseBandRow(FAuthoredKnotNetSearch& Search) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	const double Middle = 0.5 * (Net.PinTop + Net.PinBottom);
	TOptional<double> BandY;
	FAuthoredKnotPlacement BandBest;
	int32 BandDefects = TNumericLimits<int32>::Max();
	double BandDistance = TNumericLimits<double>::Max();
	const double FirstY = FMath::CeilToDouble(Search.Band->Top / Cell) * Cell;
	const double LastY = Search.Band->Bottom + ReadabilityEpsilon;
	for (int32 RowIndex = 0; SteppedRow(FirstY, Cell, RowIndex) <= LastY; ++RowIndex)
	{
		const double Y = SteppedRow(FirstY, Cell, RowIndex);
		if (NetLaneAt(Net, Y) == ELaneRow::Taken) { continue; }
		FAuthoredKnotPlacement Row = AtRow(Net, Y);
		if (PlacementInForeignBoxes(Search, Row) == EPointInBoxes::Inside) { continue; }
		const int32 Defects = CountDefects(Search, Row);
		const double Distance = FMath::Abs(Y - Middle);
		if (Defects < BandDefects || (Defects == BandDefects && Distance < BandDistance))
		{
			BandDefects = Defects;
			BandDistance = Distance;
			BandY = Y;
			BandBest = MoveTemp(Row);
		}
	}
	if (!BandY.IsSet())
	{
		BandY = Middle;
		BandBest = AtRow(Net, Middle);
	}
	Search.BestY = BandY;
	Search.Best = MoveTemp(BandBest);
}

void FAuthoredKnotNetPlacer::KeepOutOfForeignSlices(FAuthoredKnotNetSearch& Search) const
{
	const TArray<FBox2D> SliceForeign = ForeignSliceBoxes(Inputs.SliceBoxes, Search.Net.Ends);
	if (SliceForeign.IsEmpty()) { return; }
	const FAuthoredKnotPlacement Current = CurrentPlacement(Search.Net);
	const FAuthoredKnotPlacement& Kept = Search.BestY.IsSet() ? Search.Best : Current;
	if (EntersSlices(Search, SliceForeign, Kept)) { MoveToContainedRow(Search, SliceForeign, Kept); }
}

void FAuthoredKnotNetPlacer::MoveToContainedRow(
	FAuthoredKnotNetSearch& Search, const TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Kept
) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	const auto TravelAt = [&Net](const double Y) { return FMath::Abs(Y - Net.PinTop) + FMath::Abs(Y - Net.PinBottom); };
	double MaximumTravel = 0.0;
	for (const TPair<UEdGraphNode*, FVector2D>& Knot : Kept)
	{
		MaximumTravel = FMath::Max(MaximumTravel, TravelAt(Knot.Value.Y + RerouteKnotHeight * 0.5) + 2.0 * Cell);
	}
	const int32 KeptDefects = CountDefects(Search, Kept);
	TOptional<double> ContainedY;
	FAuthoredKnotPlacement Contained;
	double ContainedTravel = TNumericLimits<double>::Max();
	for (const bool bAboveSide : { Search.bAbove, !Search.bAbove })
	{
		if (Search.bExecNet && bAboveSide != Search.bAbove) { continue; }
		const double FirstY = bAboveSide ? FMath::FloorToDouble(Net.PinTop / Cell) * Cell
										 : FMath::CeilToDouble(Net.PinBottom / Cell) * Cell;
		for (int32 LaneStep = 0; LaneStep < ContainedRows; ++LaneStep)
		{
			const double Y = FirstY + (bAboveSide ? -Cell : Cell) * LaneStep;
			const double Travel = TravelAt(Y);
			if (Travel > MaximumTravel) { break; }
			if (NetRowAt(Net, Y, Cell) == ELaneRow::Taken) { continue; }
			FAuthoredKnotPlacement Row = AtRow(Net, Y);
			if (LeavesBand(Search, Row) || EntersSlices(Search, SliceForeign, Row) || CountDefects(Search, Row) > KeptDefects)
			{
				continue;
			}
			if (Travel < ContainedTravel)
			{
				ContainedTravel = Travel;
				ContainedY = Y;
				Contained = MoveTemp(Row);
			}
			break;
		}
	}
	if (!ContainedY.IsSet()) { return; }
	Search.BestY = ContainedY;
	Search.Best = MoveTemp(Contained);
}

void FAuthoredKnotNetPlacer::Commit(const FAuthoredKnotNetSearch& Search)
{
	if (!Search.BestY.IsSet()) { return; }
	Lanes.Add(FRerouteLane{ *Search.BestY, Search.Net.Left, Search.Net.Right });
	for (const TPair<UEdGraphNode*, FVector2D>& Placed : Search.Best)
	{
		if (Inputs.CurrentPositions == ECurrentPositions::Ignore
			|| !Inputs.Positions.FindChecked(Placed.Key).Equals(Placed.Value, ReadabilityEpsilon))
		{
			Moved.Add(Placed.Key, Placed.Value);
		}
	}
}

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::AtRow(const FAuthoredKnotNet& Net, const double CentreY) const
{
	FAuthoredKnotPlacement Placement;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		Placement.Add(Knot, FVector2D(Inputs.Positions.FindChecked(Knot).X, CentreY - RerouteKnotHeight * 0.5));
	}
	return Placement;
}

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::CurrentPlacement(const FAuthoredKnotNet& Net) const
{
	FAuthoredKnotPlacement Current;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		Current.Add(Knot, Inputs.Positions.FindChecked(Knot));
	}
	return Current;
}

FVector2D FAuthoredKnotNetPlacer::TopLeftIn(const FAuthoredKnotPlacement& Placement, UEdGraphNode* Node) const
{
	const FVector2D* Placed = Placement.Find(Node);
	return Placed != nullptr ? *Placed : Inputs.Positions.FindChecked(Node);
}

TOptional<FPlacedKnotWire> FAuthoredKnotNetPlacer::PlaceWire(
	const FAdapterEdgeRecord& Edge, const FAuthoredKnotPlacement& Placement
) const
{
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	const FAdapterPinRecord* SourcePin = Inputs.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* TargetPin = Inputs.PinRecords.Find(Edge.InputPin);
	if (SourcePin == nullptr || TargetPin == nullptr || !Inputs.Positions.Contains(Source)
		|| !Inputs.Positions.Contains(Target))
	{
		return {};
	}
	return FPlacedKnotWire{
		Source, Target, TopLeftIn(Placement, Source) + SourcePin->Offset, TopLeftIn(Placement, Target) + TargetPin->Offset
	};
}

ELaneRow FAuthoredKnotNetPlacer::NetLaneAt(const FAuthoredKnotNet& Net, const double Y) const
{ return LaneRowAt(Lanes, Y, FVector2D(Net.Left, Net.Right)); }

ELaneRow FAuthoredKnotNetPlacer::NetRowAt(const FAuthoredKnotNet& Net, const double Y, const double Clearance) const
{
	const FVector2D Span(Net.Left, Net.Right);
	if (RowBesideObstacles(Inputs.Obstacles, Y, Span, Clearance) == ELaneRow::Taken) { return ELaneRow::Taken; }
	return NetLaneAt(Net, Y);
}

EPointInBoxes FAuthoredKnotNetPlacer::PlacementInForeignBoxes(
	const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement
) const
{
	const FVector2D KnotHalf(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	const bool bInside = Algo::AnyOf(
		Placement,
		[&Search, &KnotHalf](const TPair<UEdGraphNode*, FVector2D>& Knot)
		{ return PointInsideAnyBox(Knot.Value + KnotHalf, Search.ForeignBoxes) == EPointInBoxes::Inside; }
	);
	return bInside ? EPointInBoxes::Inside : EPointInBoxes::Outside;
}

bool FAuthoredKnotNetPlacer::LeavesBand(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const
{
	if (Search.Band == nullptr) { return false; }
	for (const TPair<UEdGraphNode*, FVector2D>& Knot : Placement)
	{
		const double CentreY = Knot.Value.Y + RerouteKnotHeight * 0.5;
		if (CentreY < Search.Band->Top - ReadabilityEpsilon || CentreY > Search.Band->Bottom + ReadabilityEpsilon)
		{
			return true;
		}
	}
	return PlacementInForeignBoxes(Search, Placement) == EPointInBoxes::Inside;
}

bool FAuthoredKnotNetPlacer::EntersSlices(
	const FAuthoredKnotNetSearch& Search, const TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Placement
) const
{
	for (const FAdapterEdgeRecord* Edge : Search.Wires)
	{
		const TOptional<FPlacedKnotWire> Placed = PlaceWire(*Edge, Placement);
		if (!Placed.IsSet()) { continue; }
		const FVector2D Wire[] = { Placed->Start, Placed->End };
		if (SliceBoxesContact(Wire, SliceForeign, Inputs.WireCheckShape) == EPolylineBoxContact::EntersInterior)
		{
			return true;
		}
	}
	return false;
}

int32 FAuthoredKnotNetPlacer::CountDefects(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const
{
	return CountKnotsOnObstacles(Search.Net, Placement) + CountOverlappingKnots(Search.Net, Placement)
		 + CountWiresThroughObstacles(Search.Wires, Placement);
}

int32 FAuthoredKnotNetPlacer::CountKnotsOnObstacles(const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement) const
{
	int32 Defects = 0;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		const FVector2D KnotMin = TopLeftIn(Placement, Knot);
		const FBox2D KnotBox(KnotMin, KnotMin + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			Defects += Obstacle.Value.Intersect(KnotBox) ? 1 : 0;
		}
	}
	return Defects;
}

int32 FAuthoredKnotNetPlacer::CountOverlappingKnots(const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement) const
{
	int32 Defects = 0;
	for (int32 First = 0; First < Net.Knots.Num(); ++First)
	{
		for (int32 Second = First + 1; Second < Net.Knots.Num(); ++Second)
		{
			const FVector2D A = TopLeftIn(Placement, Net.Knots[First]);
			const FVector2D B = TopLeftIn(Placement, Net.Knots[Second]);
			if (FMath::Abs(A.X - B.X) < RerouteKnotWidth && FMath::Abs(A.Y - B.Y) < RerouteKnotHeight) { ++Defects; }
		}
	}
	return Defects;
}

int32 FAuthoredKnotNetPlacer::CountWiresThroughObstacles(
	const TArray<const FAdapterEdgeRecord*>& Wires, const FAuthoredKnotPlacement& Placement
) const
{
	int32 Defects = 0;
	for (const FAdapterEdgeRecord* Edge : Wires)
	{
		const TOptional<FPlacedKnotWire> Placed = PlaceWire(*Edge, Placement);
		if (!Placed.IsSet()) { continue; }
		const TArray<FVector2D> Rendered =
			FK2RerouteRouter::BuildCheckPolyline(TArray<FVector2D>{ Placed->Start, Placed->End }, Inputs.WireCheckShape);
		const FBoundedPolyline Checked = MakeBoundedPolyline(Rendered);
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			if (Obstacle.Key == Placed->Source || Obstacle.Key == Placed->Target) { continue; }
			Defects += BoundedPolylineContact(Checked, Obstacle.Value) == EPolylineBoxContact::EntersInterior ? 1 : 0;
		}
	}
	return Defects;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredKnotNets(const FAuthoredKnotNetInputs& Inputs, TArray<FRerouteLane>& Lanes)
{ return FAuthoredKnotNetPlacer(Inputs, Lanes).Place(); }
}
}
