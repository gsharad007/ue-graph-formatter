/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormatterChoices.h"

#include "FormatterLog.h"

namespace GraphFormatter
{
namespace
{
constexpr int64 DecimalBase = 10;

[[nodiscard]]
TOptional<int32> AsciiDigitValue(const TCHAR Character)
{
	// WHY: FChar::IsDigit calls iswdigit, which also accepts fullwidth, Arabic-Indic and superscript digits.
	const bool bAsciiDigit = Character >= TEXT('0') && Character <= TEXT('9');
	if (!bAsciiDigit) { return {}; }
	return static_cast<int32>(Character - TEXT('0'));
}
} // namespace

TOptional<int32> ParseWholeNumber(const FStringView Text)
{
	const bool bNegative = Text.StartsWith(TEXT('-'));
	const FStringView Digits = bNegative || Text.StartsWith(TEXT('+')) ? Text.RightChop(1) : Text;
	if (Digits.IsEmpty()) { return {}; }
	int64 Magnitude = 0;
	for (const TCHAR Character : Digits)
	{
		const TOptional<int32> Digit = AsciiDigitValue(Character);
		if (!Digit.IsSet()) { return {}; }
		Magnitude = (Magnitude * DecimalBase) + Digit.GetValue();
		if (Magnitude > static_cast<int64>(MAX_int32) + 1) { return {}; }
	}
	const int64 Signed = bNegative ? -Magnitude : Magnitude;
	if (Signed > MAX_int32) { return {}; }
	return static_cast<int32>(Signed);
}

TOptional<int32> FindChoiceByName(const FString& Text, const TConstArrayView<FGraphNamedChoice> Choices)
{
	for (const FGraphNamedChoice& Choice : Choices)
	{
		if (Text.Equals(Choice.Name, ESearchCase::IgnoreCase)) { return Choice.Value; }
	}
	return {};
}

TOptional<int32> ParseNamedChoice(const FString& Text, const TConstArrayView<FGraphNamedChoice> Choices)
{
	const FString Trimmed = Text.TrimStartAndEnd();
	const TOptional<int32> Named = FindChoiceByName(Trimmed, Choices);
	if (Named.IsSet()) { return Named; }
	const TOptional<int32> Number = ParseWholeNumber(Trimmed);
	if (!Number.IsSet()) { return {}; }
	for (const FGraphNamedChoice& Choice : Choices)
	{
		if (Choice.Value == Number.GetValue()) { return Number; }
	}
	return {};
}

FString NameOfChoice(const TConstArrayView<FGraphNamedChoice> Choices, const int32 Value)
{
	for (const FGraphNamedChoice& Choice : Choices)
	{
		if (Choice.Value == Value) { return Choice.Name; }
	}
	return FString::FromInt(Value);
}

FString JoinChoiceNames(const TConstArrayView<FGraphNamedChoice> Choices)
{
	TArray<FString> Names;
	for (const FGraphNamedChoice& Choice : Choices)
	{
		Names.Add(Choice.Name);
	}
	return FString::Join(Names, TEXT("|"));
}

int32 ReadChoiceSwitch(
	const TAutoConsoleVariable<FString>& Switch, const TConstArrayView<FGraphNamedChoice> Choices, const int32 Fallback
)
{
	const FString Text = Switch.GetValueOnAnyThread();
	const TOptional<int32> Value = ParseNamedChoice(Text, Choices);
	if (Value.IsSet()) { return Value.GetValue(); }
	static TSet<FString> Reported;
	const FString Name = IConsoleManager::Get().FindConsoleObjectName(Switch.operator->());
	const FString Key = FString::Printf(TEXT("%s=%s"), *Name, *Text);
	if (!Reported.Contains(Key))
	{
		Reported.Add(Key);
		UE_LOG(
			LogGraphFormatter,
			Warning,
			TEXT("%s has the unknown value '%s'; it reads as %s. Values: %s."),
			*Name,
			*Text,
			*NameOfChoice(Choices, Fallback),
			*JoinChoiceNames(Choices)
		);
	}
	return Fallback;
}
} // namespace GraphFormatter
