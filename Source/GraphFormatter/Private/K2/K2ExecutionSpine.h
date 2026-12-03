/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class UEdGraphNode;
class UEdGraphPin;

namespace GraphFormatter::K2
{
/**
 * The execution output that continues the straight line (R1, Docs/FORMATTING_STYLES.md). One output
 * linked: that one. Several: the arm that reaches the most nodes, so the arm with extra steps before
 * a merge and the continuing arm of an early exit both win. Ties and Sequence nodes (every output
 * runs) use pin order. Reroute knots are followed, never counted. The other arms keep pin order:
 * an output above the spine pin is drawn above the line, one below it below.
 */
[[nodiscard]]
const UEdGraphPin* FindSpineExecutionOutput(const UEdGraphNode& Node);

/** True for the spine output above, and for the first linked execution input in pin order. */
[[nodiscard]]
bool IsSpineExecutionPin(const UEdGraphPin& Pin);
} // namespace GraphFormatter::K2
