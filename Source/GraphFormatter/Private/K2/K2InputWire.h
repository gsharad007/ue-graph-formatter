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
enum class EInputStackRelation : uint8
{
	Separate,
	Shared,
};

[[nodiscard]]
bool IsStackedInputSource(const UEdGraphNode& Node);

[[nodiscard]]
EInputStackRelation InputStackRelation(const UEdGraphNode& First, const UEdGraphNode& Second);

[[nodiscard]]
bool IsInputWire(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin);

[[nodiscard]]
bool IsTargetInputWire(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin);
} // namespace GraphFormatter::K2
