enum class ELaneOtherSide : uint8
{
	Off,
	LessTravel,
	FewerCrossings,
};

struct FLanePlanOptions
{
	double Cell = 0.0;
	double Microgrid = 0.0;
	ELaneEdges LaneEdges = ELaneEdges::Ordinary;
	int32 MaxKnots = 0;
	EUnclearLane UnclearLane = EUnclearLane::Reject;
	ELaneOtherSide OtherSide = ELaneOtherSide::Off;
};

struct FLanePlan
{
	TArray<FVector2D> Centres;
	ELaneClearance Clearance = ELaneClearance::Blocked;
};

[[nodiscard]]
bool PolylineTouchesBoxInterior(const TConstArrayView<FVector2D> Points, const FBox2D& Box)
{
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		if (SegmentIntersectsBoxInterior(Points[Index - 1], Points[Index], Box)) { return true; }
	}
	return false;
}

[[nodiscard]]
FBox2D PolylineBounds(const TConstArrayView<FVector2D> Points)
{
	FBox2D Bounds(EForceInit::ForceInit);
	for (const FVector2D& Point : Points)
	{
		Bounds += Point;
	}
	return Bounds;
}

[[nodiscard]]
int32 CountWiredPinsPassed(const UEdGraphPin* Pin, const ELaneSide Side)
{
	const UEdGraphNode* Node = Pin != nullptr ? Pin->GetOwningNodeUnchecked() : nullptr;
	if (Node == nullptr) { return 0; }
	int32 Count = 0;
	bool bBeforePin = true;
	for (const UEdGraphPin* Other : Node->Pins)
	{
		if (Other == Pin)
		{
			bBeforePin = false;
			continue;
		}
		if (Other == nullptr || Other->Direction != Pin->Direction || Other->bHidden || Other->LinkedTo.IsEmpty())
		{
			continue;
		}
		Count += bBeforePin == (Side == ELaneSide::Above) ? 1 : 0;
	}
	return Count;
}

class FRerouteLanePlanner
{
public:
	FRerouteLanePlanner(
		const FLaneRequest& InRequest,
		const TMap<UEdGraphNode*, FBox2D>& InObstacles,
		TArray<FRerouteLane>& InLanes,
		const FLanePlanOptions& InOptions
	);
	FRerouteLanePlanner(const FRerouteLanePlanner&) = delete;
	FRerouteLanePlanner& operator=(const FRerouteLanePlanner&) = delete;

	[[nodiscard]]
	FLanePlan Plan();

private:
	static constexpr int32 MaximumLaneSteps = 256;
	static constexpr int32 LanesTried = 4;
	static constexpr int32 ContainedRows = 32;
	static constexpr int32 BaseColumnSteps = 4;
	static constexpr int32 GuttersPerRow = 3;
	static constexpr int32 TracedCornerRefusals = 4;
	static constexpr int32 TracedBlockedRoutes = 6;

	enum class ERowFreedom : uint8
	{
		Taken,
		Free,
	};

	enum class ESidePick : uint8
	{
		Requested,
		Other,
	};

	enum class EPreferredRow : uint8
	{
		NotFound,
		Found,
	};

	struct FLaneChoice
	{
		TArray<FVector2D> Chosen;
		TArray<FVector2D> FirstFree;
	};

	struct FSideFrame
	{
		double Step = 0.0;
		double StartY = 0.0;
		int32 RowSteps = 0;
		int32 FreeLanesTried = 0;
	};

	struct FSideSearch
	{
		TArray<FVector2D> Chosen;
		TArray<FVector2D> FirstFree;
		int32 FreeLanes = 0;
		int32 RowsTried = 0;
		int32 CornersRefused = 0;
		int32 RoutesNotClear = 0;
		FString FreeRows;
	};

	struct FCornerAttempt
	{
		TArray<FVector2D> Centres;
		FString Refusal;
	};

	struct FRunProbe
	{
		double Y = 0.0;
		double Reach = 0.0;
		FVector2D Span = FVector2D::ZeroVector;
		TArray<FVector2D> Path;
		FBox2D OwnRun = FBox2D(EForceInit::ForceInit);
	};

	struct FInsideRowSearch
	{
		FLaneChoice Choice;
		double ClearDistance = TNumericLimits<double>::Max();
		double FreeDistance = TNumericLimits<double>::Max();
	};

	struct FContainedSearch
	{
		TArray<FVector2D> Centres;
		double Travel = TNumericLimits<double>::Max();
	};

	[[nodiscard]]
	TArray<FBox2D> CollectColumnNodes() const;
	[[nodiscard]]
	bool IsColumnNode(const TPair<UEdGraphNode*, FBox2D>& Obstacle) const;
	void TraceColumnNode(const TPair<UEdGraphNode*, FBox2D>& Obstacle) const;

	[[nodiscard]]
	TOptional<TArray<FVector2D>> TryStraightRow() const;
	[[nodiscard]]
	TArray<FVector2D> StraightCentres() const;
	[[nodiscard]]
	FLaneChoice SearchRows();
	[[nodiscard]]
	EPreferredRow TryPreferredRow(FLaneChoice& Choice) const;
	void SearchRequestedSide(FLaneChoice& Choice);
	void SearchWithCorners(FLaneChoice& Choice);
	void ConsiderOtherSide(FLaneChoice& Choice);
	[[nodiscard]]
	bool MayTryOtherSide() const;
	[[nodiscard]]
	ESidePick PickSide(const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other) const;
	void TraceSidePick(const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other, ESidePick Pick) const;
	void KeepInsideRows(FLaneChoice& Choice) const;
	[[nodiscard]]
	bool LeavesRows(const TArray<FVector2D>& Picked) const;
	[[nodiscard]]
	FLaneChoice FindInsideRows() const;
	void TryInsideRow(double Y, double Distance, FInsideRowSearch& Search) const;
	void KeepOutOfForeignSlices(FLaneChoice& Choice) const;
	void SearchContainedSide(ELaneSide Side, double MaximumTravel, FContainedSearch& Search) const;
	[[nodiscard]]
	TOptional<TArray<FVector2D>> FirstContainedCentres(double Y) const;
	[[nodiscard]]
	FLanePlan Finish(FLaneChoice Choice);
	void RecordClimb(const TArray<FVector2D>& Centres);

	[[nodiscard]]
	FSideSearch SearchSide(ELaneSide Side, ELaneCorner Corner) const;
	[[nodiscard]]
	FSideFrame MakeSideFrame(ELaneSide Side) const;
	[[nodiscard]]
	ERowFreedom TryRowColumns(double Y, ELaneCorner Corner, FSideSearch& Search) const;
	void TryRowCandidate(double Y, TArray<FVector2D> Centres, ELaneCorner Corner, FSideSearch& Search) const;
	void TryRowGutters(double Y, FSideSearch& Search) const;
	[[nodiscard]]
	TOptional<double> GutterCornerX(TConstArrayView<FVector2D> Spanned, int32 Index, double LastTriedX) const;
	[[nodiscard]]
	FCornerAttempt TryAddCorner(TArray<FVector2D> Centres) const;
	[[nodiscard]]
	TOptional<FString> CornerOnObstacle(const FVector2D& Corner) const;
	[[nodiscard]]
	bool CornerSharesClimb(const FVector2D& Corner, double LaneY) const;
	void TraceCornerRefusal(double Y, const FString& Refusal, int32 RefusalCount) const;
	void TraceBlockedRoute(double Y, const TArray<FVector2D>& Centres, int32 BlockedCount) const;
	[[nodiscard]]
	FString DescribeBlocker(const TArray<FVector2D>& Centres) const;
	void TraceSide(ELaneSide Side, ELaneCorner Corner, const FSideFrame& Frame, const FSideSearch& Search) const;

	[[nodiscard]]
	TArray<FVector2D> ColumnsAt(double Y) const;
	[[nodiscard]]
	TArray<FVector2D> KnotCentres(double LastX, double Y) const;
	[[nodiscard]]
	TArray<double> SpreadKnotXs(double LastX) const;
	[[nodiscard]]
	TArray<double> ColumnKnotXs(double LastX, double Y) const;
	[[nodiscard]]
	TArray<double> ColumnEdgesAt(double Y) const;
	[[nodiscard]]
	TArray<double> SampledColumnEdges(TConstArrayView<FVector2D> Spanned, int32 Room) const;
	[[nodiscard]]
	double LastXAt(double Y, int32 Step) const;
	[[nodiscard]]
	int32 RowsFor(int32 Cells) const;
	[[nodiscard]]
	ELaneSide RequestedSide() const;

	[[nodiscard]]
	FVector2D SpanOf(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	TArray<FVector2D> LogicalPath(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	TArray<FVector2D> CheckedPath(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool IsRowTaken(double Y, const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool IsRowSpanTaken(double Y, const FVector2D& Span) const;
	[[nodiscard]]
	bool IsKnotRunTaken(double Y, const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool LaneBlocksRun(const FRerouteLane& Lane, const FRunProbe& Probe) const;
	[[nodiscard]]
	bool LaneIsFree(double Y, const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	FVector2D NodeSpanFor(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool RowTooCloseToBox(double Y, const FBox2D& Box) const;
	[[nodiscard]]
	bool RouteIsClear(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool EntersForeignSlice(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool KnotOnObstacle(const FVector2D& Centre) const;
	[[nodiscard]]
	bool CentreInForeignBox(const FVector2D& Centre) const;
	[[nodiscard]]
	bool AnyKnotOnObstacle(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool AnyKnotInForeignBox(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	bool AnyKnotOnObstacleOrForeignBox(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	double TravelAt(double Y) const;
	[[nodiscard]]
	double Travel(const TArray<FVector2D>& Centres) const;
	[[nodiscard]]
	int32 Crossings(const TArray<FVector2D>& Centres) const;
	void AddLane(const TArray<FVector2D>& Centres);

	const FLaneRequest& Request;
	const TMap<UEdGraphNode*, FBox2D>& Obstacles;
	TArray<FRerouteLane>& Lanes;
	const FLanePlanOptions Options;
	const double Cell;
	const double Microgrid;
	const FVector2D KnotHalf;
	const FVector2D Source;
	const FVector2D Target;
	const double FirstFreeX;
	const bool bKnotRun;
	const double RowPitch;
	const int32 ExitSteps;
	const int32 ColumnSteps;
	const bool bUpFromSource;
	const TArray<FBox2D> ColumnNodes;
};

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
{ }

FLanePlan FRerouteLanePlanner::Plan()
{
	TOptional<TArray<FVector2D>> Straight = TryStraightRow();
	if (Straight.IsSet())
	{
		AddLane(Straight.GetValue());
		return FLanePlan{ MoveTemp(Straight.GetValue()), ELaneClearance::Clear };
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
		TraceColumnNode(Obstacle);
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

void FRerouteLanePlanner::TraceColumnNode(const TPair<UEdGraphNode*, FBox2D>& Obstacle) const
{
	if (Request.Trace == nullptr) { return; }
	const FBox2D& Box = Obstacle.Value;
	Request.Trace->Add(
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

TOptional<TArray<FVector2D>> FRerouteLanePlanner::TryStraightRow() const
{
	if (Request.KnotCount <= 0 || CVarAuthoredReroutesTryStraight.GetValueOnAnyThread() == 0) { return {}; }
	TArray<FVector2D> Straight = StraightCentres();
	const bool bFits = !Straight.IsEmpty() && Straight[0].X - KnotHalf.X >= Source.X + Microgrid;
	if (!bFits || IsRowTaken(Straight[0].Y, Straight) || AnyKnotOnObstacleOrForeignBox(Straight)) { return {}; }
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
	if (TryPreferredRow(Choice) == EPreferredRow::Found) { return Choice; }
	SearchRequestedSide(Choice);
	SearchWithCorners(Choice);
	ConsiderOtherSide(Choice);
	return Choice;
}

FRerouteLanePlanner::EPreferredRow FRerouteLanePlanner::TryPreferredRow(FLaneChoice& Choice) const
{
	if (!Request.PreferredRow.IsSet() || Request.KnotCount != 0) { return EPreferredRow::NotFound; }
	const double Y = FMath::RoundToDouble(Request.PreferredRow.GetValue() / Microgrid) * Microgrid;
	EPreferredRow Preferred = EPreferredRow::NotFound;
	for (int32 Column = 0; Column < ColumnSteps && Preferred == EPreferredRow::NotFound; ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (!LaneIsFree(Y, Centres) || !RouteIsClear(Centres)) { continue; }
		Choice.Chosen = MoveTemp(Centres);
		Preferred = EPreferredRow::Found;
	}
	if (Request.Trace != nullptr)
	{
		const TCHAR* Outcome = Preferred == EPreferredRow::Found ? TEXT("taken") : TEXT("not clear");
		Request.Trace->Add(FString::Printf(TEXT("Trace lane preferred row: %.0f %s"), Y, Outcome));
	}
	return Preferred;
}

void FRerouteLanePlanner::SearchRequestedSide(FLaneChoice& Choice)
{
	FSideSearch Requested = SearchSide(RequestedSide(), ELaneCorner::Without);
	Choice.Chosen = MoveTemp(Requested.Chosen);
	Choice.FirstFree = MoveTemp(Requested.FirstFree);
	if (!bUpFromSource || !Choice.Chosen.IsEmpty()) { return; }
	FSideSearch Below = SearchSide(ELaneSide::Below, ELaneCorner::Without);
	Choice.Chosen = MoveTemp(Below.Chosen);
	if (Choice.FirstFree.IsEmpty()) { Choice.FirstFree = MoveTemp(Below.FirstFree); }
}

void FRerouteLanePlanner::SearchWithCorners(FLaneChoice& Choice)
{
	if (!Choice.Chosen.IsEmpty() || !Request.bCornerAtReader || Request.KnotCount != 0) { return; }
	Choice.Chosen = SearchSide(RequestedSide(), ELaneCorner::With).Chosen;
	if (bUpFromSource && Choice.Chosen.IsEmpty())
	{
		Choice.Chosen = SearchSide(ELaneSide::Below, ELaneCorner::With).Chosen;
	}
}

void FRerouteLanePlanner::ConsiderOtherSide(FLaneChoice& Choice)
{
	if (!MayTryOtherSide()) { return; }
	FSideSearch Other = SearchSide(ELaneSide::Above, ELaneCorner::Without);
	const ESidePick Pick = PickSide(Choice.Chosen, Other.Chosen);
	TraceSidePick(Choice.Chosen, Other.Chosen, Pick);
	if (Pick == ESidePick::Other) { Choice.Chosen = MoveTemp(Other.Chosen); }
}

bool FRerouteLanePlanner::MayTryOtherSide() const
{
	return Options.OtherSide != ELaneOtherSide::Off && !Request.bAbove && !bUpFromSource
		&& (Request.KnotCount == 0 || Options.OtherSide == ELaneOtherSide::FewerCrossings);
}

FRerouteLanePlanner::ESidePick FRerouteLanePlanner::PickSide(
	const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other
) const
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

void FRerouteLanePlanner::TraceSidePick(
	const TArray<FVector2D>& Requested, const TArray<FVector2D>& Other, const ESidePick Pick
) const
{
	if (Request.Trace == nullptr) { return; }
	const auto Describe = [this](const TArray<FVector2D>& Centres)
	{
		if (Centres.IsEmpty()) { return FString(TEXT("none")); }
		return FString::Printf(TEXT("row %.0f crossings %d travel %.0f"), Centres[0].Y, Crossings(Centres), Travel(Centres));
	};
	Request.Trace->Add(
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
	for (double Y = FMath::CeilToDouble(Request.Rows->X / RowPitch) * RowPitch; Y <= Request.Rows->Y + ReadabilityEpsilon;
		 Y += RowPitch)
	{
		TryInsideRow(Y, FMath::Abs(Y - Middle), Search);
	}
	return MoveTemp(Search.Choice);
}

void FRerouteLanePlanner::TryInsideRow(const double Y, const double Distance, FInsideRowSearch& Search) const
{
	for (int32 Column = 0; Column < ColumnSteps; ++Column)
	{
		TArray<FVector2D> Centres = KnotCentres(LastXAt(Y, Column), Y);
		if (IsRowTaken(Y, Centres) || AnyKnotOnObstacle(Centres) || AnyKnotInForeignBox(Centres)) { continue; }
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

void FRerouteLanePlanner::SearchContainedSide(
	const ELaneSide Side, const double MaximumTravel, FContainedSearch& Search
) const
{
	const double Step = Side == ELaneSide::Above ? -RowPitch : RowPitch;
	const double StartY = Side == ELaneSide::Above
							? FMath::FloorToDouble(FMath::Min(Source.Y, Target.Y) / RowPitch) * RowPitch
							: FMath::CeilToDouble(FMath::Max(Source.Y, Target.Y) / RowPitch) * RowPitch;
	for (int32 LaneStep = 0; LaneStep < RowsFor(ContainedRows); ++LaneStep)
	{
		const double Y = StartY + Step * LaneStep;
		const double RowTravel = TravelAt(Y);
		if (RowTravel > MaximumTravel) { return; }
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
	Result.Clearance = !Choice.Chosen.IsEmpty() ? ELaneClearance::Clear : ELaneClearance::Blocked;
	if (Choice.Chosen.IsEmpty())
	{
		if (Options.UnclearLane != EUnclearLane::Accept || Choice.FirstFree.IsEmpty()) { return Result; }
		Choice.Chosen = MoveTemp(Choice.FirstFree);
	}
	AddLane(Choice.Chosen);
	RecordClimb(Choice.Chosen);
	Result.Centres = MoveTemp(Choice.Chosen);
	return Result;
}

void FRerouteLanePlanner::RecordClimb(const TArray<FVector2D>& Centres)
{
	if (Request.Climbs == nullptr || !LaneEndsWithCorner(Centres)) { return; }
	Request.Climbs->Add(
		FRerouteLane{ Centres.Last().X, FMath::Min(Centres.Last().Y, Centres[0].Y), FMath::Max(Centres.Last().Y, Centres[0].Y) }
	);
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
		++Search.RowsTried;
		const ERowFreedom Freedom = TryRowColumns(Y, Corner, Search);
		if (Corner == ELaneCorner::With && Request.bCornerInGutters && Search.Chosen.IsEmpty()) { TryRowGutters(Y, Search); }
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
	Frame.RowSteps = Request.MaxRowSteps > 0 ? RowsFor(Request.MaxRowSteps) + 1 : RowsFor(MaximumLaneSteps);
	Frame.FreeLanesTried = RowsFor(LanesTried);
	return Frame;
}

FRerouteLanePlanner::ERowFreedom FRerouteLanePlanner::TryRowColumns(
	const double Y, const ELaneCorner Corner, FSideSearch& Search
) const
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
			TraceCornerRefusal(Y, Attempt.Refusal, Search.CornersRefused);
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
	TraceBlockedRoute(Y, Centres, Search.RoutesNotClear);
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
	if (CentreInForeignBox(Corner)) { return FCornerAttempt{ {}, TEXT("corner in a foreign box") }; }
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
	if (Request.Climbs == nullptr) { return false; }
	const double Top = FMath::Min(Corner.Y, LaneY);
	const double Bottom = FMath::Max(Corner.Y, LaneY);
	return Request.Climbs->ContainsByPredicate(
		[&](const FRerouteLane& Climb)
		{
			return FMath::Abs(Climb.Y - Corner.X) < RerouteKnotWidth + Microgrid && Climb.Left <= Bottom
				&& Climb.Right >= Top;
		}
	);
}

void FRerouteLanePlanner::TraceCornerRefusal(const double Y, const FString& Refusal, const int32 RefusalCount) const
{
	if (Request.Trace == nullptr || RefusalCount > TracedCornerRefusals) { return; }
	Request.Trace->Add(FString::Printf(TEXT("Trace lane corner refused: row %.0f, %s"), Y, *Refusal));
}

void FRerouteLanePlanner::TraceBlockedRoute(const double Y, const TArray<FVector2D>& Centres, const int32 BlockedCount) const
{
	if (Request.Trace == nullptr || BlockedCount > TracedBlockedRoutes) { return; }
	Request.Trace->Add(FString::Printf(TEXT("Trace lane not clear: row %.0f, %s"), Y, *DescribeBlocker(Centres)));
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

void FRerouteLanePlanner::TraceSide(
	const ELaneSide Side, const ELaneCorner Corner, const FSideFrame& Frame, const FSideSearch& Search
) const
{
	if (Request.Trace == nullptr) { return; }
	const FString ChosenText =
		Search.Chosen.IsEmpty() ? FString(TEXT("none")) : FString::Printf(TEXT("row %.0f"), Search.Chosen[0].Y);
	Request.Trace->Add(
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
			if (Spanned[Index].Y < Target.X - Microgrid) { return FMath::RoundToDouble(Spanned[Index].Y / Microgrid) * Microgrid; }
		}
	}
	return Target.X - Microgrid * static_cast<double>(1 + 2 * FMath::Max(0, Step - ExitSteps));
}

int32 FRerouteLanePlanner::RowsFor(const int32 Cells) const
{
	if (Request.RowPitch > 0.0)
	{
		return FMath::Max(1, FMath::FloorToInt32(static_cast<double>(Cells) * Cell / RowPitch + ReadabilityEpsilon));
	}
	return Cells;
}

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
{ return FK2RerouteRouter::BuildCheckPolyline(LogicalPath(Centres)); }

bool FRerouteLanePlanner::IsRowTaken(const double Y, const TArray<FVector2D>& Centres) const
{
	if (!bKnotRun) { return IsRowSpanTaken(Y, SpanOf(Centres)); }
	return IsKnotRunTaken(Y, Centres);
}

bool FRerouteLanePlanner::IsRowSpanTaken(const double Y, const FVector2D& Span) const
{
	return Lanes.ContainsByPredicate(
		[Y, Span](const FRerouteLane& Lane)
		{ return FMath::IsNearlyEqual(Lane.Y, Y) && Lane.Right >= Span.X && Lane.Left <= Span.Y; }
	);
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
	if (PolylineTouchesBoxInterior(Probe.Path, LaneRun)) { return true; }
	if (Lane.Path.IsEmpty()) { return false; }
	if (PolylineTouchesBoxInterior(Lane.Path, Probe.OwnRun)) { return true; }
	const TPair<FBox2D, TArray<FVector2D>> Other(PolylineBounds(Lane.Path), Lane.Path);
	return CountPolylineCrossings(Probe.Path, TConstArrayView<TPair<FBox2D, TArray<FVector2D>>>(&Other, 1)) > 0;
}

bool FRerouteLanePlanner::LaneIsFree(const double Y, const TArray<FVector2D>& Centres) const
{
	const FVector2D NodeSpan = NodeSpanFor(Centres);
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		const FBox2D& Box = Obstacle.Value;
		if (Box.Max.X < NodeSpan.X || Box.Min.X > NodeSpan.Y) { continue; }
		if (RowTooCloseToBox(Y, Box)) { return false; }
	}
	return !IsRowTaken(Y, Centres);
}

FVector2D FRerouteLanePlanner::NodeSpanFor(const TArray<FVector2D>& Centres) const
{
	if (!Request.bClearUnderReroutesOnly || Centres.IsEmpty()) { return SpanOf(Centres); }
	return FVector2D(Centres[0].X - KnotHalf.X - Cell, Centres.Last().X + KnotHalf.X + Cell);
}

bool FRerouteLanePlanner::RowTooCloseToBox(const double Y, const FBox2D& Box) const
{ return Y < Box.Max.Y + Cell - ReadabilityEpsilon && Y > Box.Min.Y - Cell + ReadabilityEpsilon; }

bool FRerouteLanePlanner::RouteIsClear(const TArray<FVector2D>& Centres) const
{
	const TArray<FVector2D> Rendered = CheckedPath(Centres);
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { continue; }
		if (PolylineTouchesBoxInterior(Rendered, Obstacle.Value)) { return false; }
	}
	for (const FBox2D& Box : Request.ForeignComponentBoxes)
	{
		if (PolylineTouchesBoxInterior(Rendered, Box)) { return false; }
	}
	return true;
}

bool FRerouteLanePlanner::EntersForeignSlice(const TArray<FVector2D>& Centres) const
{
	if (Request.SliceForeignBoxes.IsEmpty()) { return false; }
	return EntersSliceBoxes(LogicalPath(Centres), Request.SliceForeignBoxes);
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

bool FRerouteLanePlanner::CentreInForeignBox(const FVector2D& Centre) const
{ return Request.ForeignBoxes.ContainsByPredicate([&Centre](const FBox2D& Box) { return Box.IsInside(Centre); }); }

bool FRerouteLanePlanner::AnyKnotOnObstacle(const TArray<FVector2D>& Centres) const
{ return Centres.ContainsByPredicate([this](const FVector2D& Centre) { return KnotOnObstacle(Centre); }); }

bool FRerouteLanePlanner::AnyKnotInForeignBox(const TArray<FVector2D>& Centres) const
{ return Centres.ContainsByPredicate([this](const FVector2D& Centre) { return CentreInForeignBox(Centre); }); }

bool FRerouteLanePlanner::AnyKnotOnObstacleOrForeignBox(const TArray<FVector2D>& Centres) const
{
	return Centres.ContainsByPredicate([this](const FVector2D& Centre)
									   { return KnotOnObstacle(Centre) || CentreInForeignBox(Centre); });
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
