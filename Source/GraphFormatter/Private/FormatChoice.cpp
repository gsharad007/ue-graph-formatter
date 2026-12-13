/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatChoice.h"

#include "EdGraphSchema_K2.h"
#include "GraphFormattingStyle.h"
#include "K2/K2GraphFormatter.h"

namespace GraphFormatter
{
EGraphFamily GraphFamilyOf(const UEdGraphSchema* Schema)
{ return Cast<UEdGraphSchema_K2>(Schema) != nullptr ? EGraphFamily::Blueprint : EGraphFamily::Other; }

EChoiceAvailability ChoiceAvailability(const FFormatChoice Choice, const EGraphFamily Family)
{
	const bool bPlainFormat = Choice.Layout == EFormatLayout::FollowStyle && Choice.Wires == EFormatWires::FollowStyle;
	return Family == EGraphFamily::Blueprint || bPlainFormat ? EChoiceAvailability::Available
															 : EChoiceAvailability::Unavailable;
}
K2::EK2WireRouting ResolveWireRouting(const EFormatWires Wires, const FGraphFormattingStyle& Style)
{
	using K2::EK2WireRouting;
	switch (Wires)
	{
		case EFormatWires::Route:
			return EK2WireRouting::Route;
		case EFormatWires::Keep:
			return EK2WireRouting::Keep;
		case EFormatWires::FollowStyle:
			break;
	}
	return Style.bRouteWiresOnFormat ? EK2WireRouting::Route : EK2WireRouting::Keep;
}

TOptional<FString> LayoutRuleOverride(const EFormatLayout Layout)
{
	if (Layout == EFormatLayout::Tidy) { return FString(TEXT("LayoutMode = PreserveHumanLayout")); }
	return {};
}
} // namespace GraphFormatter
