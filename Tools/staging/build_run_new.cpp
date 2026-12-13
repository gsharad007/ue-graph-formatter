[[nodiscard]]
const TCHAR* BackendSummary(const EFormatterBackend Backend) noexcept
{
	switch (Backend)
	{
		case EFormatterBackend::GraphFormatter:
			return TEXT("Current GraphFormatter semantic placement and native reroute pass.");
		case EFormatterBackend::BlueprintAutoLayout:
			return TEXT("Independent MIT layered Blueprint formatter and its own reroute pass.");
		case EFormatterBackend::GraphFormatterLibavoid:
			return TEXT("Our semantic placement with external object-avoiding orthogonal routing.");
		case EFormatterBackend::ElkLayered:
			return TEXT("Independent ELK Layered placement with fixed ports and orthogonal edge sections.");
	}
	return TEXT("Unknown formatter.");
}

struct FRunSource
{
	UBlueprint& Blueprint;
	UEdGraph& Graph;
	const K2::FGraphGeometrySnapshot& Geometry;
	FGraphBenchmarkBaseline Baseline;
	TArray<FString> Topology;
	ERunManifest Manifest;
};

[[nodiscard]]
TValueOrError<void, FString> ValidateRunSource(UEdGraph& SourceGraph, const K2::FGraphGeometrySnapshot& SourceGeometry)
{
	if (!BenchmarkScope(SourceGraph).IsSet())
	{
		return MakeError(TEXT("The active graph is not a supported K2 graph with at least two semantic nodes."));
	}
	if (!SourceGeometry.IsReady()) { return MakeError(TEXT("The source geometry snapshot is not ready.")); }
	return MakeValue();
}

[[nodiscard]]
TSharedRef<FGraphFormatterBenchmarkRun> MakeEmptyRun(const FRunSource& Source, const int32 CellSize)
{
	const TSharedRef<FGraphFormatterBenchmarkRun> Run = MakeShared<FGraphFormatterBenchmarkRun>();
	Run->RunId = FDateTime::UtcNow().ToString(TEXT("%Y%m%d-%H%M%S")) + TEXT("-")
			   + FGuid::NewGuid().ToString(EGuidFormats::Short);
	Run->SourceAssetPath = Source.Blueprint.GetPathName();
	Run->SourceGraphName = Source.Graph.GetName();
	Run->ReportDirectory = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("GraphFormatter"), TEXT("Bakeoff"), Run->RunId);
	Run->CellSize = CellSize;
	return Run;
}

[[nodiscard]]
TValueOrError<void, FString> AddOriginalCopy(FGraphFormatterBenchmarkRun& Run, const FRunSource& Source, const UFormatterSettings& Settings)
{
	FBenchmarkCandidate Original;
	TValueOrError<void, FString> Copied =
		InitializeCandidateCopy(Original, Source.Blueprint, Source.Graph, Source.Geometry, TEXT("Original"));
	if (Copied.HasError()) { return Copied; }
	Run.OriginalBlueprint = Original.Blueprint;
	Run.OriginalGraph = Original.Graph;
	Run.OriginalGeometry = MoveTemp(Original.Geometry);
	Run.OriginalMetrics = MeasureGraphQuality(*Run.OriginalGraph, Run.OriginalGeometry, Source.Baseline, Settings.K2LayoutCellSize);
	return MakeValue();
}

void RunBackend(FBenchmarkCandidate& Candidate, const UFormatterSettings& Settings, const FRunSource& Source, const FString& ReportDirectory)
{
	if (Candidate.Backend == EFormatterBackend::BlueprintAutoLayout) { RunBlueprintAutoLayoutCandidate(Candidate, Settings); }
	else if (Candidate.Backend == EFormatterBackend::ElkLayered)
	{
		RunElkLayeredCandidate(Candidate, Settings, Source.Manifest == ERunManifest::Write ? ReportDirectory : FString());
	}
	else
	{
		RunGraphFormatterCandidate(Candidate, Settings, Candidate.Backend);
	}
}

void JudgeCandidate(FBenchmarkCandidate& Candidate, const FRunSource& Source, const FGraphFormatterBenchmarkRun& Run, const UFormatterSettings& Settings)
{
	Candidate.bTopologyPreserved = CaptureLogicalTopology(*Candidate.Graph) == Source.Topology;
	if (!Candidate.bTopologyPreserved)
	{
		Candidate.bSucceeded = false;
		Candidate.Diagnostics.Add(TEXT("Logical pin topology changed; this candidate is invalid."));
	}
	Candidate.Metrics = MeasureGraphQuality(*Candidate.Graph, Candidate.Geometry, Source.Baseline, Settings.K2LayoutCellSize);
	EvaluateReadabilitySafety(Candidate, Run.OriginalMetrics);
}

[[nodiscard]]
TValueOrError<void, FString> AddCandidate(
	FGraphFormatterBenchmarkRun& Run,
	const EFormatterBackend Backend,
	const FRunSource& Source,
	const FGraphFormattingStyle& Style,
	const UFormatterSettings& Settings
)
{
	FBenchmarkCandidate& Candidate = Run.Candidates.AddDefaulted_GetRef();
	Candidate.Backend = Backend;
	Candidate.DisplayName = DescribeBackend(Backend);
	Candidate.Description = BackendSummary(Backend);
	TValueOrError<void, FString> Copied =
		InitializeCandidateCopy(Candidate, Source.Blueprint, Source.Graph, Source.Geometry, BackendObjectSuffix(Backend));
	if (Copied.HasError()) { return Copied; }
	DescribeCandidateConfiguration(Candidate, Style, Settings, Run.OriginalMetrics.SemanticNodeCount, Source.Topology.Num());
	const FGraphFormattingStyle::FScopedStyleSource StyleSource(*Candidate.Graph, Source.Graph);
	const double StartTime = FPlatformTime::Seconds();
	RunBackend(Candidate, Settings, Source, Run.ReportDirectory);
	Candidate.DurationMilliseconds = (FPlatformTime::Seconds() - StartTime) * 1000.0;
	JudgeCandidate(Candidate, Source, Run, Settings);
	return MakeValue();
}

[[nodiscard]]
FBenchmarkRunOrError BuildRun(
	UBlueprint& SourceBlueprint, UEdGraph& SourceGraph, const K2::FGraphGeometrySnapshot& SourceGeometry, const ERunManifest Manifest
)
{
	TValueOrError<void, FString> Valid = ValidateRunSource(SourceGraph, SourceGeometry);
	if (Valid.HasError()) { return MakeError(Valid.StealError()); }
	const FRunSource Source{
		SourceBlueprint, SourceGraph, SourceGeometry, CaptureBaseline(SourceGraph), CaptureLogicalTopology(SourceGraph), Manifest
	};
	const FGraphFormattingStyle Style = FGraphFormattingStyle::LoadForGraph(SourceGraph);
	const TStrongObjectPtr<UFormatterSettings> StyleSettings(
		NewObject<UFormatterSettings>(GetTransientPackage(), NAME_None, RF_Transient)
	);
	Style.ApplyTo(*StyleSettings);
	const UFormatterSettings& Settings = *StyleSettings.Get();
	const TSharedRef<FGraphFormatterBenchmarkRun> Run = MakeEmptyRun(Source, Style.CellSize);
	TValueOrError<void, FString> Step = AddOriginalCopy(*Run, Source, Settings);
	if (Step.HasError()) { return MakeError(Step.StealError()); }
	for (const EFormatterBackend Backend : AllBackends)
	{
		Step = AddCandidate(*Run, Backend, Source, Style, Settings);
		if (Step.HasError()) { return MakeError(Step.StealError()); }
	}
	RandomizeBlindLabels(Run->Candidates, SourceGraph.GraphGuid);
	if (Manifest == ERunManifest::Write)
	{
		Step = Run->SaveManifest();
		if (Step.HasError()) { return MakeError(Step.StealError()); }
	}
	return MakeValue(Run);
}
