constexpr int32 MaxCellCount = 64;
constexpr int32 MaxGraphUnits = 1024;

enum class ERuleOutcome : uint8
{
	Recorded,
	NotRecorded,
	InvalidValue,
};

enum class ELanePreset : uint8
{
	Classic,
	Layer,
	Layout,
};

struct FRuleLine
{
	const FString& Value;
	int32 LineNumber{ 0 };
	const FString& Source;
};

[[nodiscard]]
TOptional<bool> ParseChoice(const FString& Value, const TCHAR* TrueName, const TCHAR* FalseName)
{
	if (Value.Equals(TrueName, ESearchCase::IgnoreCase)) { return true; }
	if (Value.Equals(FalseName, ESearchCase::IgnoreCase)) { return false; }
	return {};
}

[[nodiscard]]
TOptional<bool> ParseBoolean(const FString& Value)
{ return ParseChoice(Value, TEXT("true"), TEXT("false")); }

[[nodiscard]]
TOptional<int32> ParseInteger(const FString& Value, const int32 Minimum, const int32 Maximum)
{
	if (!Value.IsNumeric()) { return {}; }
	const int32 Parsed = FCString::Atoi(*Value);
	if (Parsed < Minimum || Parsed > Maximum) { return {}; }
	return Parsed;
}

[[nodiscard]]
TOptional<double> ParseDecimalAbove(const FString& Value, const double ExclusiveMinimum, const double Maximum)
{
	if (!Value.IsNumeric()) { return {}; }
	const double Parsed = FCString::Atod(*Value);
	if (Parsed <= ExclusiveMinimum || Parsed > Maximum) { return {}; }
	return Parsed;
}

[[nodiscard]]
TOptional<double> ParseLanePitch(const FString& Value)
{
	if (Value.Equals(TEXT("Cell"), ESearchCase::IgnoreCase)) { return 0.0; }
	return ParseDecimalAbove(Value, 0.0, TNumericLimits<double>::Max());
}

template<typename ValueType>
[[nodiscard]]
ERuleOutcome Store(const TOptional<ValueType>& Parsed, ValueType& Field)
{
	if (!Parsed.IsSet()) { return ERuleOutcome::InvalidValue; }
	Field = Parsed.GetValue();
	return ERuleOutcome::Recorded;
}

[[nodiscard]]
FString DescribeLocation(const FFileParseState& File, const int32 LineNumber)
{ return LineNumber > 0 ? FString::Printf(TEXT("%s:%d"), *File.Path, LineNumber) : File.Path; }

void AddInvalidValue(
	FGraphFormattingStyle& Style, const FFileParseState& File, const int32 LineNumber, const FString& Key, const FString& Value
)
{
	Style.bIsValid = false;
	Style.Diagnostics.Add(
		FString::Printf(TEXT("%s has invalid value '%s' for '%s'."), *DescribeLocation(File, LineNumber), *Value, *Key)
	);
}

void AddUnknownRule(FGraphFormattingStyle& Style, const FFileParseState& File, const int32 LineNumber, const FString& Key)
{
	Style.bIsValid = false;
	Style.Diagnostics.Add(FString::Printf(TEXT("%s has unknown rule '%s'."), *DescribeLocation(File, LineNumber), *Key));
}

void ApplyRemovedRule(
	FGraphFormattingStyle& Style,
	const FFileParseState& File,
	const int32 LineNumber,
	const TCHAR* Key,
	const ERemovedRuleValue RemovedValue,
	const FString& Replacement
)
{
	if (RemovedValue == ERemovedRuleValue::NoEffect)
	{
		Style.Diagnostics.Add(
			FString::Printf(
				TEXT("%s: %s was removed on 2026-12-09 and this value has no effect; delete the line."),
				*DescribeLocation(File, LineNumber),
				Key
			)
		);
		return;
	}
	Style.bIsValid = false;
	Style.Diagnostics.Add(FString::Printf(TEXT("%s: %s"), *DescribeLocation(File, LineNumber), *Replacement));
}

struct FFlagRule
{
	const TCHAR* Name;
	bool FGraphFormattingStyle::*Field;
	const TCHAR* TrueName;
	const TCHAR* FalseName;
};

[[nodiscard]]
constexpr FFlagRule TrueFalseRule(const TCHAR* Name, bool FGraphFormattingStyle::*Field)
{ return FFlagRule{ Name, Field, TEXT("true"), TEXT("false") }; }

constexpr FFlagRule FlagRules[] = {
	{ TEXT("PreserveLayoutMethod"), &FGraphFormattingStyle::bPreserveRebuildsEachGroup, TEXT("RebuildEachGroup"), TEXT("MinimalMoves") },
	{ TEXT("GridSnap"), &FGraphFormattingStyle::bKeepExecPinsInLine, TEXT("KeepExecPinsInLine"), TEXT("EveryNode") },
	{ TEXT("EventGroupOrder"), &FGraphFormattingStyle::bLifecycleSubsectionOrder, TEXT("Lifecycle"), TEXT("Authored") },
	TrueFalseRule(TEXT("AlignEventGroupBounds"), &FGraphFormattingStyle::bAlignSubsectionBounds),
	{ TEXT("EventGroupDataFlow"), &FGraphFormattingStyle::bShiftSubsectionsForDataFlow, TEXT("ShiftRight"), TEXT("Ignore") },
	{ TEXT("DocumentOrigin"), &FGraphFormattingStyle::bDocumentOrigin, TEXT("GraphOrigin"), TEXT("AuthoredFirstRoot") },
	{ TEXT("BoundEventColumn"), &FGraphFormattingStyle::bBoundEventsBeforeBinder, TEXT("BeforeBinder"), TEXT("Origin") },
	TrueFalseRule(TEXT("BranchPathClearsOverlapsOnly"), &FGraphFormattingStyle::bBranchPathClearsOverlapsOnly),
	TrueFalseRule(TEXT("JoinedNodesOnMainLineSide"), &FGraphFormattingStyle::bJoinedNodesOnMainLineSide),
	TrueFalseRule(TEXT("UnwiredExecInputBesideReader"), &FGraphFormattingStyle::bUnwiredExecInputBesideReader),
	TrueFalseRule(TEXT("EndNodesOnPinRows"), &FGraphFormattingStyle::bEndNodesOnPinRows),
	TrueFalseRule(TEXT("NestedCommentsGrowParents"), &FGraphFormattingStyle::bNestedCommentsGrowParents),
	TrueFalseRule(TEXT("CommentSplitSkipsRerouteOnlyParts"), &FGraphFormattingStyle::bCommentSplitSkipsRerouteOnlyParts),
	TrueFalseRule(TEXT("AuthoredRerouteStaysInComment"), &FGraphFormattingStyle::bAuthoredRerouteStaysInComment),
	TrueFalseRule(TEXT("RequireStableResult"), &FGraphFormattingStyle::bRequireFixedPoint),
	TrueFalseRule(TEXT("RouteWiresOnFormat"), &FGraphFormattingStyle::bRouteWiresOnFormat),
	TrueFalseRule(TEXT("RouteDataWires"), &FGraphFormattingStyle::bRouteDataWires),
	TrueFalseRule(TEXT("ReplaceAuthoredReroutes"), &FGraphFormattingStyle::bCleanUpReroutes),
	{ TEXT("WireModel"), &FGraphFormattingStyle::bStraightWireModel, TEXT("Straight"), TEXT("Spline") },
	TrueFalseRule(TEXT("ColumnReroutes"), &FGraphFormattingStyle::bColumnReroutes),
	{ TEXT("LaneReroutes"), &FGraphFormattingStyle::bLaneReroutesAtBranches, TEXT("Branches"), TEXT("ColumnEdges") },
	{ TEXT("LaneBranchReroute"), &FGraphFormattingStyle::bLaneBranchAtPreviousExit, TEXT("PreviousExit"), TEXT("NextEntry") },
	TrueFalseRule(TEXT("LaneEndsAtPreviousColumn"), &FGraphFormattingStyle::bLaneEndsAtPreviousColumn),
	TrueFalseRule(TEXT("WiresFromOnePinShareLane"), &FGraphFormattingStyle::bWiresFromOnePinShareLane),
	TrueFalseRule(TEXT("SharedLaneSingleSide"), &FGraphFormattingStyle::bSharedLaneSingleSide),
	TrueFalseRule(TEXT("LaneClearsOnlyNearReroutes"), &FGraphFormattingStyle::bLaneClearsOnlyNearReroutes),
	TrueFalseRule(TEXT("LaneClimbsToUpperReaders"), &FGraphFormattingStyle::bLaneClimbsToUpperReaders),
	TrueFalseRule(TEXT("NearMissWireTakesLane"), &FGraphFormattingStyle::bNearMissWireTakesLane),
	TrueFalseRule(TEXT("LaneEndsWithCornerReroute"), &FGraphFormattingStyle::bLaneEndsWithCornerReroute),
	TrueFalseRule(TEXT("CornerClimbInColumnGap"), &FGraphFormattingStyle::bCornerClimbInColumnGap),
	TrueFalseRule(TEXT("GenericGroupBlueprintInputs"), &FGraphFormattingStyle::bGenericGroupBlueprintInputs),
	TrueFalseRule(TEXT("DisableFormat"), &FGraphFormattingStyle::bDisableFormat),
};

struct FCountRule
{
	const TCHAR* Name;
	int32 FGraphFormattingStyle::*Field;
	int32 Minimum;
	int32 Maximum;
};

constexpr FCountRule CountRules[] = {
	{ TEXT("CellSize"), &FGraphFormattingStyle::CellSize, 1, MaxGraphUnits },
	{ TEXT("ColumnGap"), &FGraphFormattingStyle::ColumnGap, 0, MaxGraphUnits },
	{ TEXT("DataNodeGapCells"), &FGraphFormattingStyle::DataNodeGapCells, 1, MaxCellCount },
	{ TEXT("EventGroupGridCells"), &FGraphFormattingStyle::SubsectionGapCells, 1, MaxCellCount },
	{ TEXT("EventGroupMinGapCells"), &FGraphFormattingStyle::SubsectionMinGapCells, 0, MaxCellCount },
	{ TEXT("BranchPathGapCells"), &FGraphFormattingStyle::BranchSliceGapCells, 0, MaxCellCount },
	{ TEXT("CommentPadding"), &FGraphFormattingStyle::CommentPadding, 0, MaxGraphUnits },
	{ TEXT("CrossingReductionSweeps"), &FGraphFormattingStyle::CrossingReductionSweeps, 1, 32 },
	{ TEXT("WorkBudgetPerPass"), &FGraphFormattingStyle::WorkBudgetPerPass, 1000, 100000000 },
	{ TEXT("LongDataWireColumns"), &FGraphFormattingStyle::LongDataWireColumns, 1, MaxCellCount },
	{ TEXT("ObstacleClearance"), &FGraphFormattingStyle::ObstacleClearance, 0, MaxGraphUnits },
	{ TEXT("RouteSearchStep"), &FGraphFormattingStyle::RouteSearchStep, 1, MaxGraphUnits },
	{ TEXT("MaxReroutesPerWire"), &FGraphFormattingStyle::MaxRerouteKnotsPerWire, 1, MaxCellCount },
	{ TEXT("LaneMaxDistanceCells"), &FGraphFormattingStyle::LaneMaxDistanceCells, 0, 1024 },
	{ TEXT("GenericLayerGap"), &FGraphFormattingStyle::GenericLayerGap, 0, MaxGraphUnits },
	{ TEXT("GenericNodeGap"), &FGraphFormattingStyle::GenericNodeGap, 0, MaxGraphUnits },
	{ TEXT("GenericCommentPadding"), &FGraphFormattingStyle::GenericCommentPadding, 1, MaxGraphUnits },
	{ TEXT("GenericCrossingReductionSweeps"), &FGraphFormattingStyle::GenericCrossingReductionSweeps, 0, 100 },
};

using FReadChoice = int32 (*)(const FGraphFormattingStyle& Style);
using FWriteChoice = void (*)(FGraphFormattingStyle& Style, int32 Value);

template<auto Field>
[[nodiscard]]
int32 ReadChoiceField(const FGraphFormattingStyle& Style)
{ return static_cast<int32>(Style.*Field); }

template<auto Field>
void WriteChoiceField(FGraphFormattingStyle& Style, const int32 Value)
{
	using FFieldType = std::remove_reference_t<decltype(Style.*Field)>;
	Style.*Field = static_cast<FFieldType>(Value);
}

struct FChoiceListRule
{
	const TCHAR* Name;
	const FGraphNamedChoice* Choices;
	int32 ChoiceCount;
	FReadChoice Read;
	FWriteChoice Write;

	[[nodiscard]]
	TConstArrayView<FGraphNamedChoice> ChoiceView() const
	{ return TConstArrayView<FGraphNamedChoice>(Choices, ChoiceCount); }
};

template<auto Field, int32 Count>
[[nodiscard]]
constexpr FChoiceListRule ChoiceListRule(const TCHAR* Name, const FGraphNamedChoice (&Choices)[Count])
{ return FChoiceListRule{ Name, Choices, Count, &ReadChoiceField<Field>, &WriteChoiceField<Field> }; }

constexpr FChoiceListRule ChoiceListRules[] = {
	ChoiceListRule<&FGraphFormattingStyle::BranchPathPacking>(TEXT("BranchPathPacking"), BranchPathPackingChoices),
	ChoiceListRule<&FGraphFormattingStyle::LaneBundlesFromOneNode>(TEXT("LaneBundlesFromOneNode"), LaneBundleChoices),
	ChoiceListRule<&FGraphFormattingStyle::ReserveRowsForDataWires>(TEXT("ReserveRowsForDataWires"), ReservedRowChoices),
	ChoiceListRule<&FGraphFormattingStyle::GenericAlgorithm>(TEXT("GenericAlgorithm"), GenericAlgorithmChoices),
};

[[nodiscard]]
ERuleOutcome ApplyChoiceList(const FChoiceListRule& Rule, const FString& Value, FGraphFormattingStyle& Style)
{
	const TOptional<int32> Parsed = ParseNamedChoice(Value, Rule.ChoiceView());
	if (!Parsed.IsSet()) { return ERuleOutcome::InvalidValue; }
	Rule.Write(Style, Parsed.GetValue());
	return ERuleOutcome::Recorded;
}

[[nodiscard]]
ERuleOutcome ApplyVersion(const FRuleLine& Line, FGraphFormattingStyle&, FFileParseState& File)
{
	if (!Line.Value.IsNumeric()) { return ERuleOutcome::InvalidValue; }
	File.Version = FCString::Atoi(*Line.Value);
	return ERuleOutcome::NotRecorded;
}

[[nodiscard]]
ERuleOutcome ApplyInheritParentConfig(const FRuleLine& Line, FGraphFormattingStyle&, FFileParseState&)
{ return ParseBoolean(Line.Value).IsSet() ? ERuleOutcome::NotRecorded : ERuleOutcome::InvalidValue; }

[[nodiscard]]
ERuleOutcome ApplySequenceInsertion(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState& File)
{
	const TOptional<bool> Insert = ParseBoolean(Line.Value);
	if (!Insert.IsSet()) { return ERuleOutcome::InvalidValue; }
	ApplyRemovedRule(
		Style,
		File,
		Line.LineNumber,
		TEXT("AllowSequenceInsertion"),
		Insert.GetValue() ? ERemovedRuleValue::Unsupported : ERemovedRuleValue::NoEffect,
		TEXT("AllowSequenceInsertion = true is not supported: formatting keeps the graph's topology and never inserts Sequence nodes.")
	);
	return ERuleOutcome::NotRecorded;
}

[[nodiscard]]
ERuleOutcome ApplyMinimumColumnGap(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState& File)
{
	const TOptional<int32> Cells = ParseInteger(Line.Value, 1, MaxCellCount);
	if (!Cells.IsSet()) { return ERuleOutcome::InvalidValue; }
	ApplyRemovedRule(
		Style,
		File,
		Line.LineNumber,
		TEXT("MinimumColumnGapCells"),
		Cells.GetValue() == 1 ? ERemovedRuleValue::NoEffect : ERemovedRuleValue::Unsupported,
		FString::Printf(
			TEXT("MinimumColumnGapCells was replaced by ColumnGap (graph units) on 2026-12-09; write ColumnGap = %d x CellSize instead."),
			Cells.GetValue()
		)
	);
	return ERuleOutcome::NotRecorded;
}

[[nodiscard]]
ERuleOutcome ApplyLayoutMode(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState&)
{
	const TOptional<bool> Canonical = ParseChoice(Line.Value, TEXT("CanonicalReflow"), TEXT("PreserveHumanLayout"));
	if (!Canonical.IsSet()) { return ERuleOutcome::InvalidValue; }
	Style.LayoutMode = Canonical.GetValue() ? EGraphFormatterK2LayoutMode::FullReflow
											: EGraphFormatterK2LayoutMode::PreserveHumanLayout;
	return ERuleOutcome::Recorded;
}

[[nodiscard]]
FString DescribeLayoutMode(const FGraphFormattingStyle& Style)
{
	return Style.LayoutMode == EGraphFormatterK2LayoutMode::FullReflow ? TEXT("CanonicalReflow")
																	   : TEXT("PreserveHumanLayout");
}

constexpr const TCHAR* StackedInputLayoutNames[] = {
	TEXT("StackBelowReader"),
	TEXT("StackBelowConsumer"),
	TEXT("StackFromConsumerTop"),
};

[[nodiscard]]
TOptional<bool> ParseInputLayout(const FString& Value)
{
	for (const TCHAR* StackedName : StackedInputLayoutNames)
	{
		const TOptional<bool> Parsed = ParseChoice(Value, StackedName, TEXT("AboveAndBelow"));
		if (Parsed.IsSet()) { return Parsed; }
	}
	return {};
}

[[nodiscard]]
ERuleOutcome ApplyInputLayout(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState&)
{ return Store(ParseInputLayout(Line.Value), Style.bStackInputsFromConsumerTop); }

[[nodiscard]]
FString DescribeInputLayout(const FGraphFormattingStyle& Style)
{ return Style.bStackInputsFromConsumerTop ? TEXT("StackBelowReader") : TEXT("AboveAndBelow"); }

[[nodiscard]]
ERuleOutcome ApplyLaneRowSpacing(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState&)
{ return Store(ParseLanePitch(Line.Value), Style.LanePitch); }

[[nodiscard]]
FString DescribeLaneRowSpacing(const FGraphFormattingStyle& Style)
{ return Style.LanePitch > 0.0 ? FString::SanitizeFloat(Style.LanePitch, 0) : TEXT("Cell"); }

[[nodiscard]]
TOptional<ELanePreset> ParseLanePreset(const FString& Value)
{
	if (Value.Equals(TEXT("Classic"), ESearchCase::IgnoreCase)) { return ELanePreset::Classic; }
	if (Value.Equals(TEXT("Layer"), ESearchCase::IgnoreCase)) { return ELanePreset::Layer; }
	if (Value.Equals(TEXT("Layout"), ESearchCase::IgnoreCase)) { return ELanePreset::Layout; }
	return {};
}

void SetLanePresetRules(FGraphFormattingStyle& Style, const ELanePreset Preset)
{
	const bool bClassic = Preset == ELanePreset::Classic;
	Style.bLaneClearsOnlyNearReroutes = !bClassic;
	Style.bLaneClimbsToUpperReaders = !bClassic;
	Style.LaneBundlesFromOneNode = bClassic ? EGraphLaneBundles::Off : EGraphLaneBundles::Together;
	Style.ReserveRowsForDataWires = Preset == ELanePreset::Layout ? EGraphReservedRows::On : EGraphReservedRows::Off;
}

[[nodiscard]]
ERuleOutcome ApplyLaneRulePreset(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState&)
{
	const TOptional<ELanePreset> Preset = ParseLanePreset(Line.Value);
	if (!Preset.IsSet()) { return ERuleOutcome::InvalidValue; }
	SetLanePresetRules(Style, Preset.GetValue());
	const FString PresetSource = FString::Printf(TEXT("%s (LaneRulePreset = %s)"), *Line.Source, *Line.Value);
	for (const TCHAR* Key : { TEXT("LaneClearsOnlyNearReroutes"),
							  TEXT("LaneClimbsToUpperReaders"),
							  TEXT("LaneBundlesFromOneNode"),
							  TEXT("ReserveRowsForDataWires") })
	{
		Style.RuleSources.Add(Key, PresetSource);
	}
	return ERuleOutcome::NotRecorded;
}

[[nodiscard]]
ERuleOutcome ApplyEntryOrder(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState& File)
{
	if (Line.Value.IsEmpty()) { return ERuleOutcome::InvalidValue; }
	if (!File.bEntryOrderReplaced)
	{
		Style.EntryOrder.Reset();
		File.bEntryOrderReplaced = true;
	}
	FGraphEntryOrderRule& Rule = Style.EntryOrder.AddDefaulted_GetRef();
	Rule.bCatchAll = Line.Value == TEXT("*");
	Rule.Pattern = Line.Value;
	return ERuleOutcome::Recorded;
}

[[nodiscard]]
FString DescribeEntryOrder(const FGraphFormattingStyle& Style)
{
	if (Style.EntryOrder.IsEmpty()) { return TEXT("(built-in: Begin, Tick, events, End)"); }
	TArray<FString> Patterns;
	for (const FGraphEntryOrderRule& Rule : Style.EntryOrder)
	{
		Patterns.Add(Rule.Pattern);
	}
	return FString::Join(Patterns, TEXT("  "));
}

[[nodiscard]]
ERuleOutcome ApplyInputGroupSpacingScale(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState&)
{ return Store(ParseDecimalAbove(Line.Value, 0.0, 10.0), Style.GenericInputGroupSpacingScale); }

[[nodiscard]]
FString DescribeInputGroupSpacingScale(const FGraphFormattingStyle& Style)
{ return FString::SanitizeFloat(Style.GenericInputGroupSpacingScale); }

using FApplyRule = ERuleOutcome (*)(const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState& File);
using FDescribeRule = FString (*)(const FGraphFormattingStyle& Style);

struct FSpecialRule
{
	const TCHAR* Name;
	FApplyRule Apply;
	FDescribeRule Describe;
};

constexpr FSpecialRule SpecialRules[] = {
	{ TEXT("Version"), &ApplyVersion, nullptr },
	{ TEXT("InheritParentConfig"), &ApplyInheritParentConfig, nullptr },
	{ TEXT("AllowSequenceInsertion"), &ApplySequenceInsertion, nullptr },
	{ TEXT("MinimumColumnGapCells"), &ApplyMinimumColumnGap, nullptr },
	{ TEXT("LayoutMode"), &ApplyLayoutMode, &DescribeLayoutMode },
	{ TEXT("InputLayout"), &ApplyInputLayout, &DescribeInputLayout },
	{ TEXT("LaneRowSpacing"), &ApplyLaneRowSpacing, &DescribeLaneRowSpacing },
	{ TEXT("LaneRulePreset"), &ApplyLaneRulePreset, nullptr },
	{ TEXT("EntryOrder"), &ApplyEntryOrder, &DescribeEntryOrder },
	{ TEXT("GenericInputGroupSpacingScale"), &ApplyInputGroupSpacingScale, &DescribeInputGroupSpacingScale },
};

template<typename RuleType, int32 Count>
[[nodiscard]]
const RuleType* FindRule(const RuleType (&Rules)[Count], const FString& Name)
{
	for (const RuleType& Rule : Rules)
	{
		if (Name.Equals(Rule.Name, ESearchCase::IgnoreCase)) { return &Rule; }
	}
	return nullptr;
}

[[nodiscard]]
TOptional<ERuleOutcome> ApplyKnownRule(
	const FString& Name, const FRuleLine& Line, FGraphFormattingStyle& Style, FFileParseState& File
)
{
	if (const FFlagRule* Rule = FindRule(FlagRules, Name))
	{
		return Store(ParseChoice(Line.Value, Rule->TrueName, Rule->FalseName), Style.*(Rule->Field));
	}
	if (const FCountRule* Rule = FindRule(CountRules, Name))
	{
		return Store(ParseInteger(Line.Value, Rule->Minimum, Rule->Maximum), Style.*(Rule->Field));
	}
	if (const FChoiceListRule* Rule = FindRule(ChoiceListRules, Name)) { return ApplyChoiceList(*Rule, Line.Value, Style); }
	if (const FSpecialRule* Rule = FindRule(SpecialRules, Name)) { return Rule->Apply(Line, Style, File); }
	return {};
}

[[nodiscard]]
FString DescribeKnownRule(const FString& Name, const FGraphFormattingStyle& Style)
{
	if (const FFlagRule* Rule = FindRule(FlagRules, Name)) { return Style.*(Rule->Field) ? Rule->TrueName : Rule->FalseName; }
	if (const FCountRule* Rule = FindRule(CountRules, Name)) { return FString::FromInt(Style.*(Rule->Field)); }
	if (const FChoiceListRule* Rule = FindRule(ChoiceListRules, Name)) { return NameOfChoice(Rule->ChoiceView(), Rule->Read(Style)); }
	const FSpecialRule* Rule = FindRule(SpecialRules, Name);
	return Rule != nullptr && Rule->Describe != nullptr ? Rule->Describe(Style) : FString();
}

[[nodiscard]]
FString DescribeRuleSource(const FFileParseState& File, const int32 LineNumber, const FString& Key, const FString& Name)
{
	FString Source = DescribeLocation(File, LineNumber);
	if (!Key.Equals(Name, ESearchCase::IgnoreCase)) { Source += FString::Printf(TEXT(" (as %s)"), *Key); }
	return Source;
}

void ParseRule(FGraphFormattingStyle& Style, FFileParseState& File, const int32 LineNumber, const FString& Key, const FString& Value)
{
	const FString Name = CanonicalRuleName(Key);
	const FString Source = DescribeRuleSource(File, LineNumber, Key, Name);
	const TOptional<ERuleOutcome> Outcome = ApplyKnownRule(Name, FRuleLine{ Value, LineNumber, Source }, Style, File);
	if (!Outcome.IsSet())
	{
		AddUnknownRule(Style, File, LineNumber, Key);
		return;
	}
	switch (Outcome.GetValue())
	{
		case ERuleOutcome::Recorded:
			Style.RuleSources.Add(Name, Source);
			return;
		case ERuleOutcome::NotRecorded:
			return;
		case ERuleOutcome::InvalidValue:
			AddInvalidValue(Style, File, LineNumber, Key, Value);
			return;
	}
}
