[[nodiscard]]
ETopologyRestoration RestoreOriginalDirectLink(UEdGraph& Graph, const FPlannedReroute& Route, TArray<UK2Node_Knot*>& FailedKnots)
{
	RemoveFailedKnots(Graph, FailedKnots);
	UEdGraphPin* OutputPin = ResolveLivePin(Route.OutputNode, Route.OutputPinId);
	UEdGraphPin* InputPin = ResolveLivePin(Route.InputNode, Route.InputPinId);
	if (OutputPin == nullptr || InputPin == nullptr) { return ETopologyRestoration::Failed; }
	if (HasExactMutualLink(*OutputPin, *InputPin)) { return ETopologyRestoration::Intact; }

	OutputPin->Modify(false);
	InputPin->Modify(false);
	OutputPin->LinkedTo.Remove(InputPin);
	InputPin->LinkedTo.Remove(OutputPin);
	OutputPin->MakeLinkTo(InputPin, false);
	return HasExactMutualLink(*OutputPin, *InputPin) ? ETopologyRestoration::Intact : ETopologyRestoration::Failed;
}

UK2Node_Knot* CreateTransactionNeutralKnot(UEdGraph& Graph, const FVector2D& TopLeft)
{
	EObjectFlags ObjectFlags = RF_Transactional;
	if (Graph.HasAnyFlags(RF_Transient)) { ObjectFlags |= RF_Transient; }
	UK2Node_Knot* Knot = NewObject<UK2Node_Knot>(&Graph, NAME_None, ObjectFlags);
	if (!Knot) { return nullptr; }
	Graph.Nodes.Add(Knot);
	Knot->CreateNewGuid();
	Knot->PostPlacedNewNode();
	Knot->AllocateDefaultPins();
	Knot->NodePosX = FMath::RoundToInt(TopLeft.X);
	Knot->NodePosY = FMath::RoundToInt(TopLeft.Y);
	return Knot;
}

enum class EInstall : uint8
{
	Installed,
	Refused,
};

struct FInstallOutcome
{
	EInstall Install = EInstall::Refused;
	ETopologyRestoration Topology = ETopologyRestoration::Intact;
	FString Failure;
	TArray<UK2Node_Knot*> Knots;
};

[[nodiscard]]
FInstallOutcome RefusedInstall(FString Failure)
{
	FInstallOutcome Outcome;
	Outcome.Failure = MoveTemp(Failure);
	return Outcome;
}

[[nodiscard]]
FInstallOutcome InstalledOutcome(TArray<UK2Node_Knot*> Knots)
{
	FInstallOutcome Outcome;
	Outcome.Install = EInstall::Installed;
	Outcome.Knots = MoveTemp(Knots);
	return Outcome;
}

class FPackageDirtyState
{
public:
	explicit FPackageDirtyState(UEdGraph& InGraph)
		: Graph(InGraph)
		, bWasDirty(InGraph.GetOutermost()->IsDirty())
	{
	}

	void RestoreAfterFailure() const
	{
		if (!bWasDirty) { Graph.GetOutermost()->SetDirtyFlag(false); }
	}

private:
	UEdGraph& Graph;
	bool bWasDirty;
};

[[nodiscard]]
bool IsRoutableDirectLink(
	const UEdGraphPin* OutputPin, const UEdGraphPin* InputPin, const FRerouteEdge& Edge, const EMergeInputs MergeInputs
)
{
	if (OutputPin == nullptr || InputPin == nullptr) { return false; }
	const bool bMergeInput = MergeInputs == EMergeInputs::Allow && Edge.bExecution && InputPin->LinkedTo.Num() > 1;
	return (InputPin->LinkedTo.Num() == 1 || bMergeInput) && HasExactMutualLink(*OutputPin, *InputPin);
}

[[nodiscard]]
TOptional<FString> SpawnRouteKnots(
	UEdGraph& Graph, const FPlannedReroute& Route, const FEdGraphPinType& PinType, TArray<UK2Node_Knot*>& Knots
)
{
	Knots.Reserve(Route.Waypoints.Num());
	for (int32 Index = 0; Index < Route.Waypoints.Num(); ++Index)
	{
		const FVector2D TopLeft = Route.Waypoints[Index] - FVector2D(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
		UK2Node_Knot* Knot = CreateTransactionNeutralKnot(Graph, TopLeft);
		if (!Knot) { return FString(TEXT("Unreal failed to spawn a knot node.")); }
		Knot->NodeGuid = MakeDeterministicGuid(Route.Edge.StableKey, Index, Graph);
		Knot->GetInputPin()->PinType = PinType;
		Knot->GetOutputPin()->PinType = PinType;
		Knots.Add(Knot);
	}
	return {};
}

[[nodiscard]]
TOptional<FString> BoundaryStagingFailure(
	const UEdGraphSchema_K2& Schema,
	UEdGraphPin& OutputPin,
	UEdGraphPin& InputPin,
	const TConstArrayView<UK2Node_Knot*> Knots,
	const ESourceLinkReplacement SourceLinkReplacement
)
{
	ECanCreateConnectionResponse SourceResponse = CONNECT_RESPONSE_DISALLOW;
	ECanCreateConnectionResponse DestinationResponse = CONNECT_RESPONSE_DISALLOW;
	const bool bMayReplaceSourceLink = SourceLinkReplacement == ESourceLinkReplacement::ReplaceExclusive
									&& OutputPin.LinkedTo.Num() == 1 && OutputPin.LinkedTo[0] == &InputPin;
	const bool bCanStageSource = CanStageDirectConnection(
		Schema,
		OutputPin,
		*Knots[0]->GetInputPin(),
		EPinLinkReplacement::Keep,
		&SourceResponse,
		bMayReplaceSourceLink ? EPinLinkReplacement::MayReplace : EPinLinkReplacement::Keep
	);
	const bool bCanStageDestination = CanStageDirectConnection(
		Schema, *Knots.Last()->GetOutputPin(), InputPin, EPinLinkReplacement::MayReplace, &DestinationResponse
	);
	if (bCanStageSource && bCanStageDestination) { return {}; }
	return FString::Printf(
		TEXT(
			"The K2 schema rejected a staged boundary connection (source response %d, destination response %d); "
			"the exact original direct link was never replaced."
		),
		static_cast<int32>(SourceResponse),
		static_cast<int32>(DestinationResponse)
	);
}

[[nodiscard]]
TOptional<FString> InternalStagingFailure(const UEdGraphSchema_K2& Schema, const TConstArrayView<UK2Node_Knot*> Knots)
{
	for (int32 Index = 1; Index < Knots.Num(); ++Index)
	{
		ECanCreateConnectionResponse Response = CONNECT_RESPONSE_DISALLOW;
		if (CanStageDirectConnection(
				Schema, *Knots[Index - 1]->GetOutputPin(), *Knots[Index]->GetInputPin(), EPinLinkReplacement::Keep, &Response
			))
		{
			continue;
		}
		return FString::Printf(
			TEXT("The K2 schema rejected staged internal knot connection %d (response %d); the original link was never replaced."),
			Index - 1,
			static_cast<int32>(Response)
		);
	}
	return {};
}

void LinkRouteChain(UEdGraphPin& OutputPin, UEdGraphPin& InputPin, const TConstArrayView<UK2Node_Knot*> Knots)
{
	OutputPin.BreakLinkTo(&InputPin, false);
	OutputPin.MakeLinkTo(Knots[0]->GetInputPin(), false);
	for (int32 Index = 1; Index < Knots.Num(); ++Index)
	{
		Knots[Index - 1]->GetOutputPin()->MakeLinkTo(Knots[Index]->GetInputPin(), false);
	}
	Knots.Last()->GetOutputPin()->MakeLinkTo(&InputPin, false);
}

void NotifyRouteEndpoints(const FPlannedReroute& Route, const TConstArrayView<UK2Node_Knot*> Knots)
{
	for (UK2Node_Knot* Knot : Knots)
	{
		Knot->PostReconstructNode();
	}
	if (UEdGraphPin* LiveOutputPin = ResolveLivePin(Route.OutputNode, Route.OutputPinId))
	{
		LiveOutputPin->GetOwningNode()->PinConnectionListChanged(LiveOutputPin);
	}
	if (UEdGraphPin* LiveInputPin = ResolveLivePin(Route.InputNode, Route.InputPinId))
	{
		LiveInputPin->GetOwningNode()->PinConnectionListChanged(LiveInputPin);
	}
}

[[nodiscard]]
bool IsInternalChainLinked(const TConstArrayView<UK2Node_Knot*> Knots)
{
	for (int32 Index = 1; Index < Knots.Num(); ++Index)
	{
		if (!HasExactMutualLink(*Knots[Index - 1]->GetOutputPin(), *Knots[Index]->GetInputPin())) { return false; }
	}
	return true;
}

[[nodiscard]]
TOptional<FString> RouteVerificationFailure(
	const FPlannedReroute& Route, const TConstArrayView<UK2Node_Knot*> Knots, const int32 OriginalInputLinkCount
)
{
	const UEdGraphPin* OutputPin = ResolveLivePin(Route.OutputNode, Route.OutputPinId);
	const UEdGraphPin* InputPin = ResolveLivePin(Route.InputNode, Route.InputPinId);
	const bool bInternalChainInstalled = IsInternalChainLinked(Knots);
	const bool bInstalled = OutputPin != nullptr && InputPin != nullptr
						 && HasExactMutualLink(*OutputPin, *Knots[0]->GetInputPin()) && bInternalChainInstalled
						 && HasExactMutualLink(*Knots.Last()->GetOutputPin(), *InputPin)
						 && InputPin->LinkedTo.Num() == OriginalInputLinkCount && !HasExactMutualLink(*OutputPin, *InputPin);
	if (bInstalled) { return {}; }
	return FString::Printf(
		TEXT("live-output=%d live-input=%d internal-chain=%d input-link-count=%d"),
		OutputPin != nullptr ? 1 : 0,
		InputPin != nullptr ? 1 : 0,
		bInternalChainInstalled ? 1 : 0,
		InputPin != nullptr ? InputPin->LinkedTo.Num() : INDEX_NONE
	);
}

[[nodiscard]]
FInstallOutcome DiscardRouteKnots(
	UEdGraph& Graph, TArray<UK2Node_Knot*>& Knots, FString Failure, const FPackageDirtyState& PackageState
)
{
	RemoveFailedKnots(Graph, Knots);
	PackageState.RestoreAfterFailure();
	return RefusedInstall(MoveTemp(Failure));
}

[[nodiscard]]
FInstallOutcome RecoverFailedRoute(
	UEdGraph& Graph,
	const FPlannedReroute& Route,
	TArray<UK2Node_Knot*>& Knots,
	const FString& VerificationFailure,
	const FPackageDirtyState& PackageState
)
{
	FInstallOutcome Outcome;
	Outcome.Topology = RestoreOriginalDirectLink(Graph, Route, Knots);
	if (Outcome.Topology == ETopologyRestoration::Failed)
	{
		Outcome.Failure = FString::Printf(
			TEXT("FATAL topology-safety failure: a K2 node reconstructed a route endpoint (%s) and the exact original direct link could not be restored."),
			*VerificationFailure
		);
		return Outcome;
	}
	Outcome.Failure = FString::Printf(
		TEXT("A K2 node reconstructed a route endpoint (%s); the exact original direct link was restored and verified."),
		*VerificationFailure
	);
	PackageState.RestoreAfterFailure();
	return Outcome;
}

void TagGeneratedKnots(const TConstArrayView<UK2Node_Knot*> Knots, const FRerouteEdge& Edge)
{
	for (int32 Index = 0; Index < Knots.Num(); ++Index)
	{
		FMetaData& MetaData = Knots[Index]->GetOutermost()->GetMetaData();
		const FString CanonicalNodeGuid = Knots[Index]->NodeGuid.ToString(EGuidFormats::Digits);
		MetaData.SetValue(Knots[Index], GeneratedRerouteMetadataKey, *CanonicalNodeGuid);
		MetaData.SetValue(Knots[Index], TEXT("GraphFormatter.LogicalEdge"), *Edge.StableKey);
		MetaData.SetValue(Knots[Index], TEXT("GraphFormatter.RouteOrdinal"), *LexToString(Index));
	}
}

[[nodiscard]]
FInstallOutcome InstallRoute(
	UEdGraph& Graph,
	const UEdGraphSchema_K2& Schema,
	const FPlannedReroute& Route,
	const ESourceLinkReplacement SourceLinkReplacement,
	const EMergeInputs MergeInputs
)
{
	const FPackageDirtyState PackageState(Graph);
	UEdGraphPin* OutputPin = ResolveLivePin(Route.OutputNode, Route.OutputPinId);
	UEdGraphPin* InputPin = ResolveLivePin(Route.InputNode, Route.InputPinId);
	if (!IsRoutableDirectLink(OutputPin, InputPin, Route.Edge, MergeInputs))
	{
		return RefusedInstall(TEXT("The original exclusive-input, exact reciprocal direct link no longer exists."));
	}
	const int32 OriginalInputLinkCount = InputPin->LinkedTo.Num();
	const FEdGraphPinType RoutePinType =
		OutputPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Wildcard ? OutputPin->PinType : InputPin->PinType;
	TArray<UK2Node_Knot*> Knots;
	TOptional<FString> Failure = SpawnRouteKnots(Graph, Route, RoutePinType, Knots);
	if (!Failure.IsSet()) { Failure = BoundaryStagingFailure(Schema, *OutputPin, *InputPin, Knots, SourceLinkReplacement); }
	if (!Failure.IsSet()) { Failure = InternalStagingFailure(Schema, Knots); }
	if (Failure.IsSet()) { return DiscardRouteKnots(Graph, Knots, MoveTemp(*Failure), PackageState); }

	LinkRouteChain(*OutputPin, *InputPin, Knots);
	NotifyRouteEndpoints(Route, Knots);
	const TOptional<FString> VerificationFailure = RouteVerificationFailure(Route, Knots, OriginalInputLinkCount);
	if (VerificationFailure.IsSet()) { return RecoverFailedRoute(Graph, Route, Knots, *VerificationFailure, PackageState); }
	TagGeneratedKnots(Knots, Route.Edge);
	return InstalledOutcome(MoveTemp(Knots));
}

[[nodiscard]]
bool IsExclusiveDirectLink(const UEdGraphPin* OutputPin, const UEdGraphPin* InputPin)
{
	return OutputPin != nullptr && InputPin != nullptr && InputPin->LinkedTo.Num() == 1
		&& HasExactMutualLink(*OutputPin, *InputPin);
}

[[nodiscard]]
bool IsTapLinked(const FPlannedReroute& Tap, const UK2Node_Knot& Knot)
{
	const UEdGraphPin* OutputPin = ResolveLivePin(Tap.OutputNode, Tap.OutputPinId);
	const UEdGraphPin* InputPin = ResolveLivePin(Tap.InputNode, Tap.InputPinId);
	return OutputPin != nullptr && InputPin != nullptr && InputPin->LinkedTo.Num() == 1
		&& HasExactMutualLink(*Knot.GetOutputPin(), *InputPin) && !HasExactMutualLink(*OutputPin, *InputPin);
}

[[nodiscard]]
FInstallOutcome RecoverFailedTap(const FPlannedReroute& Tap, UK2Node_Knot& Knot)
{
	if (UEdGraphPin* InputPin = ResolveLivePin(Tap.InputNode, Tap.InputPinId))
	{
		Knot.GetOutputPin()->BreakLinkTo(InputPin, false);
	}
	TArray<UK2Node_Knot*> NoKnots;
	FInstallOutcome Outcome;
	Outcome.Topology = RestoreOriginalDirectLink(*Knot.GetGraph(), Tap, NoKnots);
	Outcome.Failure =
		Outcome.Topology == ETopologyRestoration::Intact
			? TEXT("A K2 node reconstructed a shared-lane endpoint; the exact original direct link was restored.")
			: TEXT("FATAL topology-safety failure: a shared-lane endpoint was reconstructed and the original direct link could not be restored.");
	return Outcome;
}

void TagTapKnot(UK2Node_Knot& Knot, const FRerouteEdge& Edge)
{
	FMetaData& MetaData = Knot.GetOutermost()->GetMetaData();
	TArray<FString> Keys = FK2RerouteRouter::GetGeneratedTapKeys(&Knot);
	Keys.Add(Edge.StableKey);
	MetaData.SetValue(&Knot, GeneratedTapsMetadataKey, *FString::Join(Keys, TEXT("\n")));
}

[[nodiscard]]
FInstallOutcome InstallTap(const UEdGraphSchema_K2& Schema, const FPlannedReroute& Tap, UK2Node_Knot& Knot)
{
	UEdGraphPin* OutputPin = ResolveLivePin(Tap.OutputNode, Tap.OutputPinId);
	UEdGraphPin* InputPin = ResolveLivePin(Tap.InputNode, Tap.InputPinId);
	UEdGraphPin* KnotOutput = Knot.GetOutputPin();
	if (KnotOutput == nullptr || !IsExclusiveDirectLink(OutputPin, InputPin))
	{
		return RefusedInstall(TEXT("The original exclusive-input, exact reciprocal direct link no longer exists."));
	}
	ECanCreateConnectionResponse Response = CONNECT_RESPONSE_DISALLOW;
	if (!CanStageDirectConnection(Schema, *KnotOutput, *InputPin, EPinLinkReplacement::MayReplace, &Response))
	{
		return RefusedInstall(FString::Printf(
			TEXT("The K2 schema rejected the shared-lane connection (response %d); the original link was kept."),
			static_cast<int32>(Response)
		));
	}
	OutputPin->BreakLinkTo(InputPin, false);
	KnotOutput->MakeLinkTo(InputPin, false);
	OutputPin->GetOwningNode()->PinConnectionListChanged(OutputPin);
	InputPin->GetOwningNode()->PinConnectionListChanged(InputPin);
	if (!IsTapLinked(Tap, Knot)) { return RecoverFailedTap(Tap, Knot); }
	TagTapKnot(Knot, Tap.Edge);
	return InstalledOutcome({});
}

[[nodiscard]]
FInstallOutcome InstallPlannedTap(
	const UEdGraphSchema_K2& Schema, const FPlannedReroute& Tap, const TMap<FString, TArray<UK2Node_Knot*>>& InstalledKnots
)
{
	const TArray<UK2Node_Knot*>* Trunk = InstalledKnots.Find(Tap.TapOfKey);
	if (Trunk == nullptr || !Trunk->IsValidIndex(Tap.TapKnotIndex))
	{
		return RefusedInstall(TEXT("The shared lane this wire taps was not installed; the direct link was kept."));
	}
	return InstallTap(Schema, Tap, *(*Trunk)[Tap.TapKnotIndex]);
}
