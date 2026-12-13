constexpr int32 AssetsPerGarbageCollection = 25;
constexpr double BenchmarkGridSize = 16.0;

enum class EQuitWhenDone : uint8
{
	Stay,
	Quit,
};

enum class EScorecardMode : uint8
{
	Canonical,
	Preserve,
};

enum class EScorecardGeometry : uint8
{
	Detached,
	Persisted,
};

enum class EScorecardEdit : uint8
{
	None,
	RemoveStackedInput,
	BypassExecStep,
};

enum class EAssetOutcome : uint8
{
	Skipped,
	Scored,
};

struct FScorecardOptions
{
	FString OutDirectory;
	FString Paths;
	FString Assets;
	FString AssetsFile;
	FString Rules;
	EScorecardGeometry Geometry{ EScorecardGeometry::Detached };
	EScorecardMode Mode{ EScorecardMode::Canonical };
	EScorecardEdit Edit{ EScorecardEdit::None };
	int32 Limit{ 0 };
	int32 RouteOverride{ -1 };
	int32 RoutingBudget{ 1000000 };
};

struct FScorecardAssets
{
	TArray<FString> Listed;
	TArray<FString> ObjectPaths;
	TArray<FString> SkippedMissing;
	int32 SkippedNotGraph{ 0 };
};

struct FScorecardTally
{
	TArray<TSharedPtr<FJsonValue>> Written;
	TArray<TSharedPtr<FJsonValue>> WriteFailed;
	TArray<TSharedPtr<FJsonValue>> Renamed;
	TSet<FString> UsedFileNames;
	int32 GraphCount{ 0 };
	int32 LoadFailed{ 0 };
	int32 GraphsUnmatched{ 0 };
};

struct FScorecardAsset
{
	const FString& ObjectPath;
	UBlueprint& Source;
	UBlueprint& Working;
};

struct FScorecardGraph
{
	const FScorecardOptions& Options;
	const FScorecardAsset& Asset;
	UEdGraph& SourceGraph;
	UEdGraph& Graph;
	K2::EK2WireRouting WireRouting{ K2::EK2WireRouting::Keep };
};

struct FPreparedFormat
{
	TSet<UEdGraphNode*> Scope;
	K2::FGraphGeometrySnapshot Geometry;
};

struct FEditRemoval
{
	UEdGraphNode* Removed{ nullptr };
	UEdGraphPin* BypassFrom{ nullptr };
	UEdGraphPin* BypassTo{ nullptr };
};

[[nodiscard]]
EQuitWhenDone SplitQuitSuffix(FString& Line)
{
	int32 Separator = INDEX_NONE;
	if (!Line.FindChar(TEXT(';'), Separator)) { return EQuitWhenDone::Stay; }
	const bool bQuit = Line.Mid(Separator + 1).TrimStartAndEnd().Equals(TEXT("Quit"), ESearchCase::IgnoreCase);
	Line.LeftInline(Separator);
	return bQuit ? EQuitWhenDone::Quit : EQuitWhenDone::Stay;
}

[[nodiscard]]
EScorecardEdit ParseEditMode(const int32 EditMode)
{
	if (EditMode == 0) { return EScorecardEdit::None; }
	return EditMode == 2 ? EScorecardEdit::BypassExecStep : EScorecardEdit::RemoveStackedInput;
}

[[nodiscard]]
FScorecardOptions ParseScorecardOptions(const FString& Line)
{
	FScorecardOptions Options;
	FString RulesValue;
	FString GeometryValue = TEXT("detached");
	FString ModeValue = TEXT("canonical");
	int32 EditMode = 0;
	FParse::Value(*Line, TEXT("Out="), Options.OutDirectory, false);
	FParse::Value(*Line, TEXT("Paths="), Options.Paths, false);
	FParse::Value(*Line, TEXT("Assets="), Options.Assets, false);
	FParse::Value(*Line, TEXT("AssetsFile="), Options.AssetsFile, false);
	FParse::Value(*Line, TEXT("Rules="), RulesValue, false);
	FParse::Value(*Line, TEXT("Limit="), Options.Limit);
	FParse::Value(*Line, TEXT("Route="), Options.RouteOverride);
	FParse::Value(*Line, TEXT("RoutingBudget="), Options.RoutingBudget);
	FParse::Value(*Line, TEXT("Geometry="), GeometryValue);
	FParse::Value(*Line, TEXT("Mode="), ModeValue);
	FParse::Value(*Line, TEXT("Edit="), EditMode);
	Options.Rules = RulesValue.Replace(TEXT("+"), TEXT("\n"));
	Options.Geometry = GeometryValue != TEXT("persisted") ? EScorecardGeometry::Detached : EScorecardGeometry::Persisted;
	Options.Mode = ModeValue == TEXT("preserve") ? EScorecardMode::Preserve : EScorecardMode::Canonical;
	Options.Edit = ParseEditMode(EditMode);
	return Options;
}

[[nodiscard]]
TOptional<TArray<FString>> ReadListedAssets(const FScorecardOptions& Options)
{
	TArray<FString> Listed = SplitList(Options.Assets);
	if (Options.AssetsFile.IsEmpty()) { return Listed; }
	TArray<FString> FileLines;
	if (!FFileHelper::LoadFileToStringArray(FileLines, *Options.AssetsFile))
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("GraphFormatter.Scorecard: could not read AssetsFile=%s"), *Options.AssetsFile);
		return {};
	}
	for (FString& FileLine : FileLines)
	{
		FileLine.TrimStartAndEndInline();
		if (!FileLine.IsEmpty()) { Listed.AddUnique(FileLine); }
	}
	return Listed;
}

void ScanListedFiles(IAssetRegistry& Registry, const TArray<FString>& Listed)
{
	TArray<FString> Files;
	for (const FString& Path : Listed)
	{
		FString File;
		const FString Package = FPackageName::ObjectPathToPackageName(Path);
		if (FPackageName::DoesPackageExist(Package, &File)) { Files.Add(File); }
	}
	Registry.ScanFilesSynchronous(Files);
}

[[nodiscard]]
bool IsGraphAsset(const FAssetData& Data)
{ return Data.IsInstanceOf(UBlueprint::StaticClass()) || Data.IsInstanceOf(UWorld::StaticClass()); }

void ClassifyListedAssets(const IAssetRegistry& Registry, FScorecardAssets& Assets)
{
	for (const FString& Path : Assets.Listed)
	{
		const FAssetData Data = Registry.GetAssetByObjectPath(FSoftObjectPath(Path));
		if (!Data.IsValid()) { Assets.SkippedMissing.Add(Path); }
		else if (IsGraphAsset(Data)) { Assets.ObjectPaths.AddUnique(Path); }
		else
		{
			++Assets.SkippedNotGraph;
		}
	}
}

void AddAssetsUnderPaths(IAssetRegistry& Registry, const FString& PathsValue, TArray<FString>& ObjectPaths)
{
	TArray<FString> Paths = SplitList(PathsValue);
	Registry.ScanPathsSynchronous(Paths, true);
	FARFilter Filter;
	Filter.ClassPaths.Add(UBlueprint::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	Filter.bRecursivePaths = true;
	for (const FString& Path : Paths)
	{
		Filter.PackagePaths.Add(FName(*Path));
	}
	TArray<FAssetData> Assets;
	Registry.GetAssets(Filter, Assets);
	for (const FAssetData& Asset : Assets)
	{
		ObjectPaths.AddUnique(Asset.GetObjectPathString());
	}
}

[[nodiscard]]
TOptional<FScorecardAssets> CollectScorecardAssets(const FScorecardOptions& Options)
{
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TOptional<TArray<FString>> Listed = ReadListedAssets(Options);
	if (!Listed.IsSet()) { return {}; }
	FScorecardAssets Assets;
	Assets.Listed = MoveTemp(Listed.GetValue());
	if (!Assets.Listed.IsEmpty())
	{
		ScanListedFiles(Registry, Assets.Listed);
		ClassifyListedAssets(Registry, Assets);
	}
	if (!Options.Paths.IsEmpty()) { AddAssetsUnderPaths(Registry, Options.Paths, Assets.ObjectPaths); }
	Assets.ObjectPaths.Sort();
	if (Options.Limit > 0 && Assets.ObjectPaths.Num() > Options.Limit) { Assets.ObjectPaths.SetNum(Options.Limit); }
	return Assets;
}

[[nodiscard]]
FString ModeRulesFor(const FScorecardOptions& Options)
{
	FString ModeRules = FString::Printf(TEXT("WorkBudgetPerPass = %d"), FMath::Clamp(Options.RoutingBudget, 1000, 100000000));
	if (Options.Mode == EScorecardMode::Preserve) { ModeRules += TEXT("\nLayoutMode = PreserveHumanLayout"); }
	return ModeRules;
}

[[nodiscard]]
bool IsRoutingWires(const FScorecardOptions& Options, const FGraphFormattingStyle& Style)
{ return Options.RouteOverride >= 0 ? Options.RouteOverride != 0 : Style.bRouteWiresOnFormat; }

[[nodiscard]]
K2::EK2WireRouting WireRoutingFor(const FScorecardOptions& Options, const FGraphFormattingStyle& Style)
{ return IsRoutingWires(Options, Style) ? K2::EK2WireRouting::Route : K2::EK2WireRouting::Keep; }

[[nodiscard]]
K2::FGraphGeometrySnapshot MeasureGraph(const UEdGraph& Target, const EScorecardGeometry Geometry)
{
	K2::FGraphGeometrySnapshot Snapshot = Geometry == EScorecardGeometry::Detached
											? K2::FGraphGeometrySnapshot::CaptureDetached(Target)
											: K2::FGraphGeometrySnapshot();
	Snapshot.Status = K2::EGraphGeometrySnapshotStatus::Ready;
	return Snapshot;
}

[[nodiscard]]
TSharedRef<FJsonObject> MeasureBenchmark(
	const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry, const Benchmark::FGraphBenchmarkBaseline& Baseline
)
{ return MetricsToJson(Benchmark::MeasureGraphQuality(Graph, Geometry, Baseline, BenchmarkGridSize)); }

[[nodiscard]]
TSharedRef<FJsonObject> StartRecord(const FScorecardGraph& Context, const double CellSize)
{
	TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
	Record->SetNumberField(TEXT("schema"), SchemaVersion);
	Record->SetStringField(TEXT("asset"), Context.Asset.ObjectPath);
	Record->SetStringField(TEXT("graph"), Context.SourceGraph.GetName());
	Record->SetStringField(TEXT("graph_path"), Context.SourceGraph.GetPathName());
	Record->SetStringField(TEXT("rules"), Context.Options.Rules);
	Record->SetBoolField(TEXT("route_wires"), Context.WireRouting == K2::EK2WireRouting::Route);
	Record->SetNumberField(TEXT("cell"), CellSize);
	return Record;
}

[[nodiscard]]
TOptional<FPreparedFormat> PrepareFormat(
	const FScorecardGraph& Context, const TSet<UEdGraphNode*>& Scope, const K2::FGraphGeometrySnapshot& Geometry
)
{
	const int32 CollapseMode = CVarScorecardRemoveUserReroutes.GetValueOnAnyThread();
	const bool bCollapsed = CollapseMode != 0 && CollapseUserReroutes(Context.Graph, CollapseMode) > 0;
	if (!bCollapsed) { return FPreparedFormat{ Scope, Geometry }; }
	TOptional<TSet<UEdGraphNode*>> Rebuilt = FormatScopeOf(Context.Graph);
	if (!Rebuilt.IsSet()) { return {}; }
	return FPreparedFormat{ MoveTemp(Rebuilt.GetValue()), MeasureGraph(Context.Graph, Context.Options.Geometry) };
}

[[nodiscard]]
K2::FK2FormatResult RecordFirstPass(const FScorecardGraph& Context, FJsonObject& Record, const FPreparedFormat& Prepared)
{
	const double FormatStart = FPlatformTime::Seconds();
	K2::FK2FormatResult First = K2::FK2GraphFormatter::Format(Context.Graph, Prepared.Geometry, Prepared.Scope, Context.WireRouting);
	Record.SetNumberField(TEXT("format_seconds"), FPlatformTime::Seconds() - FormatStart);
	Record.SetObjectField(TEXT("result"), ResultToJson(First));
	Record.SetObjectField(TEXT("after"), CaptureState(Context.Graph, &Prepared.Geometry));
	return First;
}

[[nodiscard]]
bool IsCandidateElsewhere(const FVector2D& Candidate, const UEdGraphNode& Node)
{ return FMath::RoundToInt(Candidate.X) != Node.NodePosX || FMath::RoundToInt(Candidate.Y) != Node.NodePosY; }

[[nodiscard]]
bool DoesCandidateDiffer(const UEdGraph& Graph, const K2::FK2FormatResult& First)
{
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = Pointer.Get();
		const FVector2D* Candidate = Node != nullptr ? First.PrimaryCandidatePositions.Find(Node->GetFName()) : nullptr;
		if (Candidate != nullptr && IsCandidateElsewhere(*Candidate, *Node)) { return true; }
	}
	return false;
}

void MoveToCandidatePositions(UEdGraph& Graph, const K2::FK2FormatResult& First)
{
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		const FVector2D* Candidate = Node != nullptr ? First.PrimaryCandidatePositions.Find(Node->GetFName()) : nullptr;
		if (Candidate == nullptr) { continue; }
		Node->NodePosX = FMath::RoundToInt(Candidate->X);
		Node->NodePosY = FMath::RoundToInt(Candidate->Y);
	}
}

void RecordCandidate(const FScorecardGraph& Context, FJsonObject& Record, const K2::FK2FormatResult& First)
{
	if (!DoesCandidateDiffer(Context.Graph, First)) { return; }
	const TStrongObjectPtr<UBlueprint> CandidateCopy(
		K2::DuplicateBlueprintKeepingName(Context.Asset.Source, TEXT("ScorecardCandidate"))
	);
	UEdGraph* CandidateGraph =
		CandidateCopy.IsValid() ? FindDuplicatedGraph(*CandidateCopy, Context.Asset.Source, Context.SourceGraph) : nullptr;
	if (CandidateGraph == nullptr) { return; }
	MoveToCandidatePositions(*CandidateGraph, First);
	const K2::FGraphGeometrySnapshot CandidateGeometry = MeasureGraph(*CandidateGraph, Context.Options.Geometry);
	Record.SetObjectField(TEXT("candidate"), CaptureState(*CandidateGraph, &CandidateGeometry));
}

void RecordFormatPass(
	const FScorecardGraph& Context,
	FJsonObject& Record,
	const TSet<UEdGraphNode*>& Scope,
	const TCHAR* ResultField,
	const TCHAR* StateField
)
{
	const K2::FGraphGeometrySnapshot Geometry = MeasureGraph(Context.Graph, Context.Options.Geometry);
	const K2::FK2FormatResult Result = K2::FK2GraphFormatter::Format(Context.Graph, Geometry, Scope, Context.WireRouting);
	Record.SetObjectField(ResultField, ResultToJson(Result));
	const K2::FGraphGeometrySnapshot StateGeometry = MeasureGraph(Context.Graph, Context.Options.Geometry);
	Record.SetObjectField(StateField, CaptureState(Context.Graph, &StateGeometry));
}

void RecordSecondPass(const FScorecardGraph& Context, FJsonObject& Record)
{
	const TOptional<TSet<UEdGraphNode*>> Scope = FormatScopeOf(Context.Graph);
	if (Scope.IsSet()) { RecordFormatPass(Context, Record, Scope.GetValue(), TEXT("second_pass"), TEXT("second")); }
}

[[nodiscard]]
TArray<UEdGraphPin*> WiredExecPins(const UEdGraphNode& Node, const EEdGraphPinDirection Direction)
{
	TArray<UEdGraphPin*> Pins;
	for (UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin != nullptr && Pin->Direction == Direction && !Pin->LinkedTo.IsEmpty() && IsExecutionPin(*Pin)) { Pins.Add(Pin); }
	}
	return Pins;
}

[[nodiscard]]
bool HasWiredDataOutput(const UEdGraphNode& Node)
{
	return Node.Pins.ContainsByPredicate(
		[](const UEdGraphPin* Pin)
		{ return Pin != nullptr && Pin->Direction == EGPD_Output && !Pin->LinkedTo.IsEmpty() && !IsExecutionPin(*Pin); }
	);
}

[[nodiscard]]
bool HasLinkedPin(const UEdGraphNode& Node)
{ return Node.Pins.ContainsByPredicate([](const UEdGraphPin* Pin) { return Pin != nullptr && !Pin->LinkedTo.IsEmpty(); }); }

[[nodiscard]]
TArray<UEdGraphNode*> BranchingNodes(const UEdGraph& Graph)
{
	TArray<UEdGraphNode*> Branching;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		if (Node != nullptr && !Node->IsA<UK2Node_Knot>() && WiredExecPins(*Node, EGPD_Output).Num() >= 2)
		{
			Branching.Add(Node);
		}
	}
	Branching.Sort([](const UEdGraphNode& A, const UEdGraphNode& B) { return A.GetName() < B.GetName(); });
	return Branching;
}

[[nodiscard]]
bool IsSimpleExecStep(const UEdGraphNode& Step)
{
	const TArray<UEdGraphPin*> Inputs = WiredExecPins(Step, EGPD_Input);
	const TArray<UEdGraphPin*> Outputs = WiredExecPins(Step, EGPD_Output);
	const bool bOneWireIn = Inputs.Num() == 1 && Inputs[0]->LinkedTo.Num() == 1;
	const bool bOneWireOut = Outputs.Num() == 1 && Outputs[0]->LinkedTo.Num() == 1;
	return bOneWireIn && bOneWireOut && !HasWiredDataOutput(Step);
}

[[nodiscard]]
TOptional<FEditRemoval> BypassThrough(const UEdGraphNode& Node, UEdGraphPin& Output)
{
	UEdGraphNode* Step = Output.LinkedTo[0] != nullptr ? Output.LinkedTo[0]->GetOwningNodeUnchecked() : nullptr;
	if (Step == nullptr || Step == &Node || Step->IsA<UK2Node_Knot>() || !IsSimpleExecStep(*Step)) { return {}; }
	UEdGraphPin* Next = WiredExecPins(*Step, EGPD_Output)[0]->LinkedTo[0];
	if (Next == nullptr || Next->GetOwningNodeUnchecked() == Step) { return {}; }
	return FEditRemoval{ Step, &Output, Next };
}

[[nodiscard]]
FEditRemoval ChooseExecBypass(const UEdGraph& Graph)
{
	TArray<FEditRemoval> Candidates;
	for (const UEdGraphNode* Node : BranchingNodes(Graph))
	{
		for (UEdGraphPin* Output : WiredExecPins(*Node, EGPD_Output))
		{
			const TOptional<FEditRemoval> Bypass = BypassThrough(*Node, *Output);
			if (Bypass.IsSet()) { Candidates.Add(Bypass.GetValue()); }
		}
	}
	return Candidates.IsEmpty() ? FEditRemoval{} : Candidates[Candidates.Num() / 2];
}

[[nodiscard]]
FEditRemoval ChooseStackedInput(const UEdGraph& Graph)
{
	FEditRemoval Removal;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		if (Node == nullptr || !HasLinkedPin(*Node) || !K2::IsStackedInputSource(*Node)) { continue; }
		if (Removal.Removed == nullptr || Node->GetName() < Removal.Removed->GetName()) { Removal.Removed = Node; }
	}
	return Removal;
}

[[nodiscard]]
FEditRemoval ChooseEditRemoval(const UEdGraph& Graph, const EScorecardEdit Edit)
{
	switch (Edit)
	{
		case EScorecardEdit::None:
			return FEditRemoval{};
		case EScorecardEdit::RemoveStackedInput:
			return ChooseStackedInput(Graph);
		case EScorecardEdit::BypassExecStep:
			return ChooseExecBypass(Graph);
	}
	return FEditRemoval{};
}

void ApplyEditRemoval(UEdGraph& Graph, const FEditRemoval& Removal)
{
	Removal.Removed->BreakAllNodeLinks();
	Graph.RemoveNode(Removal.Removed);
	if (Removal.BypassFrom != nullptr && Removal.BypassTo != nullptr) { Removal.BypassFrom->MakeLinkTo(Removal.BypassTo); }
}

void RecordEditPass(const FScorecardGraph& Context, FJsonObject& Record)
{
	const FEditRemoval Removal = ChooseEditRemoval(Context.Graph, Context.Options.Edit);
	if (Removal.Removed == nullptr) { return; }
	Record.SetStringField(TEXT("edit_removed"), Removal.Removed->NodeGuid.ToString(EGuidFormats::Digits));
	Record.SetStringField(TEXT("edit_kind"), Removal.BypassFrom != nullptr ? TEXT("exec-bypass") : TEXT("stacked-input"));
	ApplyEditRemoval(Context.Graph, Removal);
	const TOptional<TSet<UEdGraphNode*>> Scope = FormatScopeOf(Context.Graph);
	if (Scope.IsSet()) { RecordFormatPass(Context, Record, Scope.GetValue(), TEXT("edit_pass"), TEXT("edited")); }
}

[[nodiscard]]
TSharedPtr<FJsonObject> RecordGraph(const FScorecardGraph& Context, const double CellSize)
{
	const TOptional<TSet<UEdGraphNode*>> Scope = FormatScopeOf(Context.Graph);
	if (!Scope.IsSet()) { return nullptr; }
	const TSharedRef<FJsonObject> Record = StartRecord(Context, CellSize);
	const K2::FGraphGeometrySnapshot Geometry = MeasureGraph(Context.Graph, Context.Options.Geometry);
	Record->SetObjectField(TEXT("before"), CaptureState(Context.Graph, &Geometry));
	const Benchmark::FGraphBenchmarkBaseline Baseline = Benchmark::CaptureBaseline(Context.Graph);
	Record->SetObjectField(TEXT("benchmark_before"), MeasureBenchmark(Context.Graph, Geometry, Baseline));
	const TOptional<FPreparedFormat> Prepared = PrepareFormat(Context, Scope.GetValue(), Geometry);
	if (!Prepared.IsSet()) { return nullptr; }
	const K2::FK2FormatResult First = RecordFirstPass(Context, *Record, Prepared.GetValue());
	RecordCandidate(Context, *Record, First);
	Record->SetObjectField(TEXT("benchmark_after"), MeasureBenchmark(Context.Graph, Geometry, Baseline));
	RecordSecondPass(Context, *Record);
	RecordEditPass(Context, *Record);
	return Record;
}

void NoteRenamedFile(FScorecardTally& Tally, const FString& FileName, const FString& PreferredFileName, const UEdGraph& SourceGraph)
{
	UE_LOG(
		LogGraphFormatter,
		Display,
		TEXT("Scorecard: %s is taken; %s goes to %s"),
		*PreferredFileName,
		*SourceGraph.GetPathName(),
		*FileName
	);
	const TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
	Entry->SetStringField(TEXT("file"), FileName);
	Entry->SetStringField(TEXT("preferred"), PreferredFileName);
	Entry->SetStringField(TEXT("graph_path"), SourceGraph.GetPathName());
	Tally.Renamed.Add(MakeShared<FJsonValueObject>(Entry));
}

[[nodiscard]]
FString ClaimFileName(FScorecardTally& Tally, const FString& Stem, const UEdGraph& SourceGraph)
{
	const FString PreferredFileName = Stem + TEXT(".json");
	FString FileName = PreferredFileName;
	for (int32 Suffix = 2; Tally.UsedFileNames.Contains(FileName); ++Suffix)
	{
		FileName = FString::Printf(TEXT("%s__%d.json"), *Stem, Suffix);
	}
	Tally.UsedFileNames.Add(FileName);
	if (FileName != PreferredFileName) { NoteRenamedFile(Tally, FileName, PreferredFileName, SourceGraph); }
	return FileName;
}

void WriteRecord(FScorecardTally& Tally, const FString& OutDirectory, const FString& FileName, const TSharedRef<FJsonObject>& Record)
{
	const FString FilePath = FPaths::Combine(OutDirectory, FileName);
	if (WriteJson(Record, FilePath))
	{
		Tally.Written.Add(MakeShared<FJsonValueString>(FileName));
		++Tally.GraphCount;
		return;
	}
	UE_LOG(LogGraphFormatter, Error, TEXT("Scorecard: could not write %s"), *FilePath);
	Tally.WriteFailed.Add(MakeShared<FJsonValueString>(FileName));
}

void ScoreGraph(const FScorecardOptions& Options, const FScorecardAsset& Asset, UEdGraph& SourceGraph, FScorecardTally& Tally)
{
	const FGraphFormattingStyle GraphStyle = FGraphFormattingStyle::LoadForGraph(SourceGraph);
	if (GraphStyle.bDisableFormat) { return; }
	UEdGraph* Graph = FindDuplicatedGraph(Asset.Working, Asset.Source, SourceGraph);
	if (Graph == nullptr)
	{
		UE_LOG(
			LogGraphFormatter, Warning, TEXT("Scorecard: no copy of %s in the transient Blueprint; skipped"), *SourceGraph.GetPathName()
		);
		++Tally.GraphsUnmatched;
		return;
	}
	const FGraphFormattingStyle::FScopedStyleSource StyleSource(*Graph, SourceGraph);
	const FScorecardGraph Context{ Options, Asset, SourceGraph, *Graph, WireRoutingFor(Options, GraphStyle) };
	const TSharedPtr<FJsonObject> Record = RecordGraph(Context, GraphStyle.CellSize);
	if (!Record.IsValid()) { return; }
	const FString Stem = SanitizeFileName(Asset.Source.GetName() + TEXT("__") + SourceGraph.GetName());
	const FString FileName = ClaimFileName(Tally, Stem, SourceGraph);
	WriteRecord(Tally, Options.OutDirectory, FileName, Record.ToSharedRef());
}

[[nodiscard]]
bool IsScoredGraph(const UEdGraph* SourceGraph)
{
	return SourceGraph != nullptr && !FBlueprintEditorUtils::IsGraphIntermediate(SourceGraph)
		&& !SourceGraph->GetName().EndsWith(TEXT("_MERGED"));
}

[[nodiscard]]
UBlueprint* BlueprintOfAsset(UObject* Loaded)
{
	if (const UWorld* World = Cast<UWorld>(Loaded); World != nullptr && World->PersistentLevel != nullptr)
	{
		return World->PersistentLevel->GetLevelScriptBlueprint(true);
	}
	return Cast<UBlueprint>(Loaded);
}

[[nodiscard]]
EAssetOutcome ScoreAsset(const FScorecardOptions& Options, const FString& ObjectPath, FScorecardTally& Tally)
{
	UObject* Loaded = LoadObject<UObject>(nullptr, *ObjectPath);
	const TStrongObjectPtr<UBlueprint> Source(BlueprintOfAsset(Loaded));
	if (!Source.IsValid())
	{
		if (Cast<UWorld>(Loaded) != nullptr) { return EAssetOutcome::Skipped; }
		UE_LOG(LogGraphFormatter, Warning, TEXT("Scorecard: could not load %s"), *ObjectPath);
		++Tally.LoadFailed;
		return EAssetOutcome::Skipped;
	}
	const TStrongObjectPtr<UBlueprint> Working(K2::DuplicateBlueprintKeepingName(*Source.Get(), TEXT("Scorecard")));
	if (!Working.IsValid()) { return EAssetOutcome::Skipped; }
	const FScorecardAsset Asset{ ObjectPath, *Source.Get(), *Working.Get() };
	TArray<UEdGraph*> SourceGraphs;
	Source->GetAllGraphs(SourceGraphs);
	for (UEdGraph* SourceGraph : SourceGraphs)
	{
		if (IsScoredGraph(SourceGraph)) { ScoreGraph(Options, Asset, *SourceGraph, Tally); }
	}
	return EAssetOutcome::Scored;
}

[[nodiscard]]
FScorecardTally ScoreAssets(const FScorecardOptions& Options, const TArray<FString>& ObjectPaths)
{
	FScorecardTally Tally;
	for (int32 AssetIndex = 0; AssetIndex < ObjectPaths.Num(); ++AssetIndex)
	{
		const FString& ObjectPath = ObjectPaths[AssetIndex];
		if (AssetIndex > 0 && AssetIndex % AssetsPerGarbageCollection == 0) { CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS); }
		if (ScoreAsset(Options, ObjectPath, Tally) == EAssetOutcome::Scored)
		{
			UE_LOG(LogGraphFormatter, Display, TEXT("Scorecard: %d/%d %s"), AssetIndex + 1, ObjectPaths.Num(), *ObjectPath);
		}
	}
	return Tally;
}

[[nodiscard]]
TArray<TSharedPtr<FJsonValue>> StringValues(const TArray<FString>& Strings)
{
	TArray<TSharedPtr<FJsonValue>> Values;
	for (const FString& Text : Strings)
	{
		Values.Add(MakeShared<FJsonValueString>(Text));
	}
	return Values;
}

void AddManifestSettings(FJsonObject& Manifest, const FScorecardOptions& Options, const FGraphFormattingStyle& ProjectStyle)
{
	Manifest.SetNumberField(TEXT("schema"), SchemaVersion);
	Manifest.SetStringField(TEXT("created"), FDateTime::UtcNow().ToIso8601());
	Manifest.SetStringField(TEXT("rules"), Options.Rules);
	Manifest.SetBoolField(TEXT("route_wires"), IsRoutingWires(Options, ProjectStyle));
	Manifest.SetStringField(TEXT("mode"), Options.Mode == EScorecardMode::Preserve ? TEXT("preserve") : TEXT("canonical"));
	Manifest.SetBoolField(TEXT("shift_subsections_for_data_flow"), ProjectStyle.bShiftSubsectionsForDataFlow);
	Manifest.SetStringField(
		TEXT("geometry"),
		Options.Geometry == EScorecardGeometry::Detached ? TEXT("detached: panel-free node widgets prepassed at 1:1, persisted positions")
														 : TEXT("persisted: saved NodeWidth/NodeHeight or 160x80 fallback")
	);
	Manifest.SetNumberField(TEXT("cell"), ProjectStyle.CellSize);
	Manifest.SetNumberField(TEXT("grid_rule_period"), FAppStyle::GetFloat(TEXT("Graph.Panel.GridRulePeriod")));
	Manifest.SetNumberField(TEXT("snap_grid"), SNodePanel::GetSnapGridSize());
	Manifest.SetNumberField(TEXT("routing_budget"), ProjectStyle.WorkBudgetPerPass);
	Manifest.SetNumberField(TEXT("max_knots_setting"), ProjectStyle.MaxRerouteKnotsPerWire);
	Manifest.SetStringField(TEXT("style"), ProjectStyle.SourcePath);
}

void AddManifestCounts(FJsonObject& Manifest, const FScorecardAssets& Assets, const FScorecardTally& Tally)
{
	Manifest.SetNumberField(TEXT("assets"), Assets.ObjectPaths.Num());
	Manifest.SetNumberField(TEXT("listed"), Assets.Listed.Num());
	Manifest.SetNumberField(TEXT("skipped_not_graph"), Assets.SkippedNotGraph);
	Manifest.SetNumberField(TEXT("load_failed"), Tally.LoadFailed);
	Manifest.SetArrayField(TEXT("skipped_missing"), StringValues(Assets.SkippedMissing));
	Manifest.SetNumberField(TEXT("graphs_unmatched"), Tally.GraphsUnmatched);
	Manifest.SetArrayField(TEXT("renamed_files"), Tally.Renamed);
	Manifest.SetNumberField(TEXT("write_failed"), Tally.WriteFailed.Num());
	Manifest.SetArrayField(TEXT("write_failed_files"), Tally.WriteFailed);
	Manifest.SetArrayField(TEXT("graphs"), Tally.Written);
}

void WriteManifest(
	const FScorecardOptions& Options, const FScorecardAssets& Assets, const FScorecardTally& Tally, const FGraphFormattingStyle& ProjectStyle
)
{
	const TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
	AddManifestSettings(*Manifest, Options, ProjectStyle);
	AddManifestCounts(*Manifest, Assets, Tally);
	if (!WriteJson(Manifest, FPaths::Combine(Options.OutDirectory, TEXT("manifest.json"))))
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("Scorecard: could not write the manifest to %s"), *Options.OutDirectory);
	}
}

void ReportScorecardDone(const FScorecardOptions& Options, const FScorecardAssets& Assets, const FScorecardTally& Tally)
{
	UE_LOG(
		LogGraphFormatter,
		Display,
		TEXT("Scorecard: wrote %d graph(s) from %d asset(s) to %s"),
		Tally.GraphCount,
		Assets.ObjectPaths.Num(),
		*Options.OutDirectory
	);
	if (Tally.WriteFailed.IsEmpty()) { return; }
	UE_LOG(
		LogGraphFormatter,
		Error,
		TEXT("Scorecard: %d graph file(s) could not be written; see write_failed_files in the manifest"),
		Tally.WriteFailed.Num()
	);
}

void RunScorecard(const TArray<FString>& Arguments)
{
	// WORKAROUND: -ExecCmds passes a trailing ";Quit" to this command; honour it after the run.
	FString Line = FString::Join(Arguments, TEXT(" "));
	const EQuitWhenDone QuitWhenDone = SplitQuitSuffix(Line);
	ON_SCOPE_EXIT
	{
		if (QuitWhenDone == EQuitWhenDone::Quit) { FPlatformMisc::RequestExit(false, TEXT("GraphFormatter.Scorecard")); }
	};
	FScorecardOptions Options = ParseScorecardOptions(Line);
	if (Options.OutDirectory.IsEmpty())
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("GraphFormatter.Scorecard: Out=<directory> is required."));
		return;
	}
	Options.OutDirectory = FPaths::ConvertRelativePathToFull(Options.OutDirectory);
	IFileManager::Get().MakeDirectory(*Options.OutDirectory, true);
	const TOptional<FScorecardAssets> Assets = CollectScorecardAssets(Options);
	if (!Assets.IsSet()) { return; }
	const FGraphFormattingStyle::FScopedRuleOverride ModeOverride(ModeRulesFor(Options));
	const FGraphFormattingStyle::FScopedRuleOverride Override(Options.Rules);
	const FGraphFormattingStyle ProjectStyle = FGraphFormattingStyle::Load();
	if (!ProjectStyle.bIsValid)
	{
		UE_LOG(
			LogGraphFormatter,
			Error,
			TEXT("Scorecard: the style with these rules is invalid; nothing was measured. %s"),
			*FString::Join(ProjectStyle.Diagnostics, TEXT(" | "))
		);
		return;
	}
	const FScorecardTally Tally = ScoreAssets(Options, Assets->ObjectPaths);
	WriteManifest(Options, Assets.GetValue(), Tally, ProjectStyle);
	ReportScorecardDone(Options, Assets.GetValue(), Tally);
}

