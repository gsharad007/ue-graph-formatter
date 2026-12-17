// Copyright Unknown Worlds, Inc. All rights reserved.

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

[[nodiscard]]
bool IsSpineExecutionPin(const UEdGraphPin& Pin, const UEdGraphPin* SpineOutput);
} // namespace GraphFormatter::K2
