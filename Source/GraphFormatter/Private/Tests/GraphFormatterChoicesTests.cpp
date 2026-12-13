/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormatterChoices.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Internationalization/Regex.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"

namespace GraphFormatter::ChoicesTests
{
constexpr TCHAR ExhaustiveAlphabet[] = {
	TEXT('+'), TEXT('-'), TEXT('0'), TEXT('1'),      TEXT('9'),
	TEXT('.'), TEXT('x'), TEXT(' '), TEXT('\u0661'), TEXT('\uFF11'),
};
constexpr int32 ExhaustiveAlphabetSize = UE_ARRAY_COUNT(ExhaustiveAlphabet);
constexpr int32 ExhaustiveMaxLength = 4;

constexpr TCHAR OddCharacters[] = {
	TEXT('\u0661'), TEXT('\uFF11'), TEXT('\u0966'), TEXT('\u00B2'), TEXT('.'),
	TEXT('e'),      TEXT('+'),      TEXT('-'),      TEXT(' '),
};
constexpr int32 OddCharacterCount = UE_ARRAY_COUNT(OddCharacters);
constexpr int32 OddCharacterOdds = 16;
constexpr int32 LargestDecimalDigit = 9;
constexpr int32 RandomCaseCount = 20000;
constexpr int32 RandomMaxDigits = 12;
constexpr int32 PropertySeed = 20261212;
constexpr int32 ReportedFailureLimit = 8;

struct FWholeNumberOracle
{
	FRegexPattern AsciiWholeNumber{ TEXT("^[+-]?[0-9]+$") };

	[[nodiscard]]
	TOptional<int32> Expected(const FString& Text) const
	{
		FRegexMatcher Matcher(AsciiWholeNumber, Text);
		if (!Matcher.FindNext()) { return {}; }
		const int64 Value = FCString::Atoi64(*Text);
		if (Value < MIN_int32 || Value > MAX_int32) { return {}; }
		return static_cast<int32>(Value);
	}
};

struct FMismatchLog
{
	int32 Checked{ 0 };
	int32 Mismatches{ 0 };
	TArray<FString> FirstFailures;
};

[[nodiscard]]
FString DescribeCodeUnits(const FString& Text)
{
	TArray<FString> Units;
	for (const TCHAR Unit : Text)
	{
		Units.Add(FString::Printf(TEXT("U+%04X"), static_cast<uint32>(Unit)));
	}
	return FString::Printf(TEXT("[%s]"), *FString::Join(Units, TEXT(" ")));
}

[[nodiscard]]
FString DescribeParsed(const TOptional<int32>& Value)
{ return Value.IsSet() ? FString::FromInt(Value.GetValue()) : FString(TEXT("unset")); }

void CheckOne(const FWholeNumberOracle& Oracle, const FString& Text, FMismatchLog& Log)
{
	++Log.Checked;
	const TOptional<int32> Expected = Oracle.Expected(Text);
	const TOptional<int32> Actual = ParseWholeNumber(Text);
	if (Expected == Actual) { return; }
	++Log.Mismatches;
	if (Log.FirstFailures.Num() >= ReportedFailureLimit) { return; }
	Log.FirstFailures.Add(
		FString::Printf(
			TEXT("input %s: expected %s, got %s"), *DescribeCodeUnits(Text), *DescribeParsed(Expected), *DescribeParsed(Actual)
		)
	);
}

[[nodiscard]]
FString ExhaustiveString(const int32 Index, const int32 Length)
{
	FString Text;
	int32 Remaining = Index;
	for (int32 Position = 0; Position < Length; ++Position)
	{
		Text.AppendChar(ExhaustiveAlphabet[Remaining % ExhaustiveAlphabetSize]);
		Remaining /= ExhaustiveAlphabetSize;
	}
	return Text;
}

void CheckEveryShortString(const FWholeNumberOracle& Oracle, FMismatchLog& Log)
{
	int32 Count = 1;
	for (int32 Length = 0; Length <= ExhaustiveMaxLength; ++Length)
	{
		for (int32 Index = 0; Index < Count; ++Index)
		{
			CheckOne(Oracle, ExhaustiveString(Index, Length), Log);
		}
		Count *= ExhaustiveAlphabetSize;
	}
}

[[nodiscard]]
TCHAR RandomDigitOrOdd(FRandomStream& Stream)
{
	const int32 OddRoll = Stream.RandRange(0, OddCharacterOdds - 1);
	if (OddRoll == 0) { return OddCharacters[Stream.RandRange(0, OddCharacterCount - 1)]; }
	return static_cast<TCHAR>(TEXT('0') + Stream.RandRange(0, LargestDecimalDigit));
}

[[nodiscard]]
FString RandomNumberLike(FRandomStream& Stream)
{
	constexpr TCHAR Signs[] = { TEXT('+'), TEXT('-') };
	FString Text;
	if (Stream.RandRange(0, 2) > 0) { Text.AppendChar(Signs[Stream.RandRange(0, 1)]); }
	const int32 Digits = Stream.RandRange(1, RandomMaxDigits);
	for (int32 Position = 0; Position < Digits; ++Position)
	{
		Text.AppendChar(RandomDigitOrOdd(Stream));
	}
	return Text;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FParseWholeNumberPropertyTest,
	"Project.Unit Tests.GraphFormatter.Choices.ParseWholeNumberProperty",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FParseWholeNumberPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FWholeNumberOracle Oracle;
	FMismatchLog Log;
	CheckEveryShortString(Oracle, Log);
	const TCHAR* NonAsciiDigits[] = { TEXT("\u0661"), TEXT("\uFF11"), TEXT("\u0966"), TEXT("\u00B2"), TEXT("1\u0661") };
	for (const TCHAR* Text : NonAsciiDigits)
	{
		CheckOne(Oracle, Text, Log);
	}
	FRandomStream Stream(PropertySeed);
	for (int32 Case = 0; Case < RandomCaseCount; ++Case)
	{
		CheckOne(Oracle, RandomNumberLike(Stream), Log);
	}
	for (const FString& Failure : Log.FirstFailures)
	{
		AddError(FString::Printf(TEXT("seed %d, %s"), PropertySeed, *Failure));
	}
	TestEqual(
		*FString::Printf(TEXT("strings whose parse differs from ^[+-]?[0-9]+$ in int32 range (of %d)"), Log.Checked),
		Log.Mismatches,
		0
	);
	return true;
}

struct FWholeNumberCase
{
	const TCHAR* Text;
	TOptional<int32> Expected;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FParseWholeNumberBoundariesTest,
	"Project.Unit Tests.GraphFormatter.Choices.ParseWholeNumberBoundaries",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FParseWholeNumberBoundariesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FWholeNumberCase Cases[] = {
		{ TEXT("2147483647"),           MAX_int32 },
		{ TEXT("+2147483647"),          MAX_int32 },
		{ TEXT("2147483648"),           {}        },
		{ TEXT("-2147483648"),          MIN_int32 },
		{ TEXT("-2147483649"),          {}        },
		{ TEXT("99999999999999999999"), {}        },
		{ TEXT("+"),                    {}        },
		{ TEXT("-"),                    {}        },
		{ TEXT(""),					 {}        },
		{ TEXT("+-1"),                  {}        },
		{ TEXT(" 1"),                   {}        },
		{ TEXT("1 "),                   {}        },
		{ TEXT("1.0"),                  {}        },
		{ TEXT("1e3"),                  {}        },
		{ TEXT("+5"),                   5         },
		{ TEXT("-0"),                   0         },
		{ TEXT("007"),                  7         },
	};
	for (const FWholeNumberCase& Case : Cases)
	{
		TestEqual(
			*FString::Printf(TEXT("'%s'"), Case.Text), DescribeParsed(ParseWholeNumber(Case.Text)), DescribeParsed(Case.Expected)
		);
	}
	return true;
}
} // namespace GraphFormatter::ChoicesTests

#endif
