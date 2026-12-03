/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class UEdGraphNode;
class UEdGraphPin;

namespace GraphFormatter::K2
{
/**
 * A pure node with no execution pins and not a reroute: the provider that rule 6 stacks below its
 * consumer.
 */
[[nodiscard]]
bool IsStackedInputSource(const UEdGraphNode& Node);

/**
 * A data wire from a stacked input source to its consumer. Rule 6 places inputs below the consumer,
 * left-aligned with it, so these wires run backward and may pass over nodes by design. Readability
 * measurement never counts them as backward or as wire-under-node.
 */
[[nodiscard]]
bool IsInputWire(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin);

/**
 * An input wire into the consumer's Target (`self`) pin. Rule 6 stacks that input above the
 * consumer, so the wire crosses the other wires entering the consumer below the Target pin.
 * Readability measurement does not count a crossing between this wire and another wire into the
 * same consumer.
 */
[[nodiscard]]
bool IsTargetInputWire(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin);
} // namespace GraphFormatter::K2
