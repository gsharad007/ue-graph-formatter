/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2RerouteCleanup.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphSchema_K2.h"
#include "K2/K2RerouteRouter.h"
#include "K2Node_Knot.h"
#include "UObject/LinkerLoad.h"

namespace GraphFormatter::K2
{
namespace
{
[[nodiscard]]
bool IsRemovableKnot(const UK2Node_Knot& Knot, const TSet<UEdGraphNode*>& Scope)
{
	const UEdGraphPin* Input = Knot.GetInputPin();
	const UEdGraphPin* Output = Knot.GetOutputPin();
	return Input != nullptr && Output != nullptr && Scope.Contains(&Knot) && Knot.NodeComment.IsEmpty()
		&& !FK2RerouteRouter::IsGeneratedRerouteNode(&Knot) && Input->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec
		&& Output->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec && !Input->IsSnapped() && !Output->IsSnapped();
}

[[nodiscard]]
bool AcceptsDirectLink(const UEdGraphSchema& Schema, const UEdGraphPin& Source, const UEdGraphPin& Reader)
{
	const FPinConnectionResponse Response = Schema.CanCreateConnection(&Source, &Reader);
	return Response.Response == CONNECT_RESPONSE_MAKE || Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_B;
}

[[nodiscard]]
bool IsDirectReader(const UEdGraphSchema& Schema, const UEdGraphPin& Source, const UEdGraphPin& Reader)
{ return Reader.Direction == EGPD_Input && Reader.LinkedTo.Num() == 1 && AcceptsDirectLink(Schema, Source, Reader); }
} // namespace

void FK2RerouteCleanup::Find(const UEdGraph& Graph, const TSet<UEdGraphNode*>& Scope)
{
	Nets.Reset();
	Knots.Reset();
	const UEdGraphSchema* Schema = Graph.GetSchema();
	if (Schema == nullptr) { return; }
	TSet<const UK2Node_Knot*> Visited;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UK2Node_Knot* Start = Cast<UK2Node_Knot>(Pointer.Get());
		if (Start == nullptr || Visited.Contains(Start)) { continue; }
		TOptional<FNet> Net = RemovableNet(GatherNet(*Start, Scope, Visited), *Schema);
		if (!Net.IsSet()) { continue; }
		Knots.Append(Net->Knots);
		Nets.Add(MoveTemp(*Net));
	}
}

FK2RerouteCleanup::FGatheredNet FK2RerouteCleanup::GatherNet(
	UK2Node_Knot& Start, const TSet<UEdGraphNode*>& Scope, TSet<const UK2Node_Knot*>& Visited
)
{
	FGatheredNet Gathered;
	Visited.Add(&Start);
	TArray<UK2Node_Knot*> Pending{ &Start };
	while (!Pending.IsEmpty())
	{
		UK2Node_Knot* Knot = Pending.Pop(EAllowShrinking::No);
		Gathered.Net.Knots.Add(Knot);
		if (!IsRemovableKnot(*Knot, Scope)) { Gathered.Removal = ENetRemoval::Kept; }
		for (const UEdGraphPin* Pin : { Knot->GetInputPin(), Knot->GetOutputPin() })
		{
			if (Pin != nullptr) { GatherLinks(*Pin, Scope, Visited, Pending, Gathered); }
		}
	}
	return Gathered;
}

void FK2RerouteCleanup::GatherLinks(
	const UEdGraphPin& Pin,
	const TSet<UEdGraphNode*>& Scope,
	TSet<const UK2Node_Knot*>& Visited,
	TArray<UK2Node_Knot*>& Pending,
	FGatheredNet& Gathered
)
{
	for (UEdGraphPin* Linked : Pin.LinkedTo)
	{
		UEdGraphNode* Owner = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
		if (Owner == nullptr)
		{
			Gathered.Removal = ENetRemoval::Kept;
			continue;
		}
		if (UK2Node_Knot* Other = Cast<UK2Node_Knot>(Owner))
		{
			if (!Visited.Contains(Other))
			{
				Visited.Add(Other);
				Pending.Add(Other);
			}
			continue;
		}
		if (!Scope.Contains(Owner)) { Gathered.Removal = ENetRemoval::Kept; }
		(Pin.Direction == EGPD_Input ? Gathered.Sources : Gathered.Net.Readers).AddUnique(Linked);
	}
}

TOptional<FK2RerouteCleanup::FNet> FK2RerouteCleanup::RemovableNet(FGatheredNet Gathered, const UEdGraphSchema& Schema)
{
	const bool bOneSource = Gathered.Sources.Num() == 1;
	if (Gathered.Removal == ENetRemoval::Kept || !bOneSource || Gathered.Net.Readers.IsEmpty()) { return {}; }
	UEdGraphPin* Source = Gathered.Sources[0];
	if (Source->Direction != EGPD_Output) { return {}; }
	if (Source->GetOwningNode()->IsAutomaticallyPlacedGhostNode()) { return {}; }
	for (const UEdGraphPin* Reader : Gathered.Net.Readers)
	{
		if (Reader->GetOwningNode()->IsAutomaticallyPlacedGhostNode()) { return {}; }
		if (!IsDirectReader(Schema, *Source, *Reader)) { return {}; }
	}
	Gathered.Net.Source = Source;
	return MoveTemp(Gathered.Net);
}

TValueOrError<void, FString> FK2RerouteCleanup::Apply(UEdGraph& Graph)
{
	SaveState(Graph);
	RelinkNets();
	if (TOptional<FString> Failure = VerifyAndRemoveKnots(Graph))
	{
		Restore(Graph);
		return MakeError(MoveTemp(*Failure));
	}
	return MakeValue();
}

void FK2RerouteCleanup::SaveState(UEdGraph& Graph)
{
	SavedNodes = Graph.Nodes;
	SavedLinks.Reset();
	TSet<UEdGraphPin*> SavedPins;
	TSet<UEdGraphNode*> ModifiedNodes;
	Graph.Modify();
	for (const FNet& Net : Nets)
	{
		SavePinLinks(Net.Source, SavedPins, ModifiedNodes);
		for (UEdGraphPin* Reader : Net.Readers)
		{
			SavePinLinks(Reader, SavedPins, ModifiedNodes);
		}
		for (UK2Node_Knot* Knot : Net.Knots)
		{
			SavePinLinks(Knot->GetInputPin(), SavedPins, ModifiedNodes);
			SavePinLinks(Knot->GetOutputPin(), SavedPins, ModifiedNodes);
		}
	}
}

void FK2RerouteCleanup::SavePinLinks(UEdGraphPin* Pin, TSet<UEdGraphPin*>& SavedPins, TSet<UEdGraphNode*>& ModifiedNodes)
{
	if (Pin == nullptr || SavedPins.Contains(Pin)) { return; }
	SavedPins.Add(Pin);
	SavedLinks.Emplace(Pin, Pin->LinkedTo);
	UEdGraphNode* Owner = Pin->GetOwningNode();
	if (ModifiedNodes.Contains(Owner)) { return; }
	ModifiedNodes.Add(Owner);
	Owner->Modify();
}

void FK2RerouteCleanup::RelinkNets() const
{
	for (const FNet& Net : Nets)
	{
		for (UK2Node_Knot* Knot : Net.Knots)
		{
			Knot->GetInputPin()->BreakAllPinLinks(false, false);
			Knot->GetOutputPin()->BreakAllPinLinks(false, false);
		}
		for (UEdGraphPin* Reader : Net.Readers)
		{
			Net.Source->MakeLinkTo(Reader, false);
		}
	}
}

TOptional<FString> FK2RerouteCleanup::VerifyAndRemoveKnots(UEdGraph& Graph) const
{
	for (const FNet& Net : Nets)
	{
		if (TOptional<FString> Failure = UnverifiedLink(Net)) { return Failure; }
		for (UK2Node_Knot* Knot : Net.Knots)
		{
			Graph.Nodes.RemoveSingle(Knot);
		}
	}
	return {};
}

TOptional<FString> FK2RerouteCleanup::UnverifiedLink(const FNet& Net)
{
	for (const UEdGraphPin* Reader : Net.Readers)
	{
		const bool bLinked = Reader->LinkedTo.Num() == 1 && Reader->LinkedTo[0] == Net.Source
						  && Net.Source->LinkedTo.Contains(Reader);
		if (bLinked) { continue; }
		return FString::Printf(
			TEXT("the direct link %s -> %s could not be verified"),
			*Net.Source->GetOwningNode()->GetName(),
			*Reader->GetOwningNode()->GetName()
		);
	}
	return {};
}

void FK2RerouteCleanup::Restore(UEdGraph& Graph) const
{
	Graph.Nodes = SavedNodes;
	for (const TPair<UEdGraphPin*, TArray<UEdGraphPin*>>& Saved : SavedLinks)
	{
		Saved.Key->LinkedTo = Saved.Value;
	}
}

void FK2RerouteCleanup::Commit() const
{
	for (UK2Node_Knot* Knot : Knots)
	{
		FLinkerLoad::InvalidateExport(Knot);
	}
}
} // namespace GraphFormatter::K2
