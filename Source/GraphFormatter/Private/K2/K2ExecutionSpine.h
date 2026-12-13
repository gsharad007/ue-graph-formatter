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
enum class EArmEnd : uint8
{
	Continues,
	DeadEnd,
};

struct FSpineArm
{
	int32 ReachedNodes{ 0 };
	EArmEnd End{ EArmEnd::Continues };
};

[[nodiscard]]
int32 ChooseFirstNotDeadEndUnlessShortArm(TConstArrayView<FSpineArm> Arms);

[[nodiscard]]
const UEdGraphPin* FindSpineExecutionOutput(const UEdGraphNode& Node);

[[nodiscard]]
bool IsSpineExecutionPin(const UEdGraphPin& Pin);
} // namespace GraphFormatter::K2
