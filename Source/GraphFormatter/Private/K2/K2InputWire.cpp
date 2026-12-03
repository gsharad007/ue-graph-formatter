/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2InputWire.h"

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

bool IsInputWire(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin)
{
	if (IsExecution(OutputPin) || IsExecution(InputPin)) { return false; }
	const UEdGraphNode* Source = OutputPin.GetOwningNodeUnchecked();
	return Source != nullptr && IsStackedInputSource(*Source);
}

bool IsTargetInputWire(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin)
{ return InputPin.PinName == UEdGraphSchema_K2::PN_Self && IsInputWire(OutputPin, InputPin); }
} // namespace GraphFormatter::K2
