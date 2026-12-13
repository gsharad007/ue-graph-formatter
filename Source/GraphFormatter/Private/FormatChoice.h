/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class UEdGraphSchema;

namespace GraphFormatter
{
struct FGraphFormattingStyle;

namespace K2
{
enum class EK2WireRouting : uint8;
}

enum class EFormatLayout : uint8
{
	FollowStyle,
	Tidy,
};

enum class EFormatWires : uint8
{
	FollowStyle,
	Route,
	Keep,
};

struct FFormatChoice
{
	EFormatLayout Layout = EFormatLayout::FollowStyle;
	EFormatWires Wires = EFormatWires::FollowStyle;
};

enum class EGraphFamily : uint8
{
	Blueprint,
	Other,
};

enum class EChoiceAvailability : uint8
{
	Available,
	Unavailable,
};

[[nodiscard]]
EGraphFamily GraphFamilyOf(const UEdGraphSchema* Schema);

[[nodiscard]]
EChoiceAvailability ChoiceAvailability(FFormatChoice Choice, EGraphFamily Family);

[[nodiscard]]
K2::EK2WireRouting ResolveWireRouting(EFormatWires Wires, const FGraphFormattingStyle& Style);

[[nodiscard]]
TOptional<FString> LayoutRuleOverride(EFormatLayout Layout);
} // namespace GraphFormatter
