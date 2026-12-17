// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "CoreMinimal.h"
#include "HAL/IConsoleManager.h"

namespace GraphFormatter
{
struct FGraphNamedChoice
{
	const TCHAR* Name;
	int32 Value;
};

[[nodiscard]]
TOptional<int32> ParseWholeNumber(FStringView Text);

[[nodiscard]]
TOptional<int32> FindChoiceByName(const FString& Text, TConstArrayView<FGraphNamedChoice> Choices);

[[nodiscard]]
TOptional<int32> ParseNamedChoice(const FString& Text, TConstArrayView<FGraphNamedChoice> Choices);

[[nodiscard]]
FString NameOfChoice(TConstArrayView<FGraphNamedChoice> Choices, int32 Value);

[[nodiscard]]
FString JoinChoiceNames(TConstArrayView<FGraphNamedChoice> Choices);

[[nodiscard]]
int32 ReadChoiceSwitch(const TAutoConsoleVariable<FString>& Switch, TConstArrayView<FGraphNamedChoice> Choices, int32 Fallback);
} // namespace GraphFormatter
