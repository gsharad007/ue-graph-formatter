/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2InputWire.h"

#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "K2Node.h"
#include "K2Node_Knot.h"

namespace GraphFormatter::K2
{
namespace
{
[[nodiscard]]
bool IsExecution(const UEdGraphPin& Pin)
{ return Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }
} // namespace

bool IsStackedInputSource(const UEdGraphNode& Node)
{
	if (Node.IsA<UK2Node_Knot>()) { return false; }
	const UK2Node* K2Node = Cast<UK2Node>(&Node);
	if (K2Node == nullptr || !K2Node->IsNodePure()) { return false; }
	return !Node.Pins.ContainsByPredicate([](const UEdGraphPin* Pin) { return Pin != nullptr && IsExecution(*Pin); });
}

namespace
{
void AddStackReaders(const UEdGraphNode& Source, TSet<const UEdGraphNode*>& Visited, TSet<const UEdGraphNode*>& Readers)
{
	if (Visited.Contains(&Source)) { return; }
	Visited.Add(&Source);
	for (const UEdGraphPin* Pin : Source.Pins)
	{
		if (Pin == nullptr || Pin->Direction != EGPD_Output || IsExecution(*Pin)) { continue; }
		for (const UEdGraphPin* Linked : Pin->LinkedTo)
		{
			const UEdGraphNode* Reader = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
			if (Reader == nullptr) { continue; }
			if (IsStackedInputSource(*Reader)) { AddStackReaders(*Reader, Visited, Readers); }
			else
			{
				Readers.Add(Reader);
			}
		}
	}
}

[[nodiscard]]
TSet<const UEdGraphNode*> StackReadersOf(const UEdGraphNode& Source)
{
	TSet<const UEdGraphNode*> Visited;
	TSet<const UEdGraphNode*> Readers;
	AddStackReaders(Source, Visited, Readers);
	return Readers;
}
} // namespace

EInputStackRelation InputStackRelation(const UEdGraphNode& First, const UEdGraphNode& Second)
{
	if (!IsStackedInputSource(First) || !IsStackedInputSource(Second)) { return EInputStackRelation::Separate; }
	const TSet<const UEdGraphNode*> FirstReaders = StackReadersOf(First);
	const bool bShared = FirstReaders.Intersect(StackReadersOf(Second)).Num() > 0;
	return bShared ? EInputStackRelation::Shared : EInputStackRelation::Separate;
}

bool IsInputWire(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin)
{
	if (IsExecution(OutputPin) || IsExecution(InputPin)) { return false; }
	const UEdGraphNode* Source = OutputPin.GetOwningNodeUnchecked();
	return Source != nullptr && IsStackedInputSource(*Source);
}

bool IsTargetInputWire(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin)
{ return InputPin.PinName == UEdGraphSchema_K2::PN_Self && IsInputWire(OutputPin, InputPin); }
} // namespace GraphFormatter::K2
