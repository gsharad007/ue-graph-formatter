/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "GraphFormattingStyle.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

namespace GraphFormatter::Tests
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FGraphFormattingProjectStyleTest,
	"Project.Unit Tests.GraphFormatter.Style.ProjectCanonicalContract",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FGraphFormattingProjectStyleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UFormatterSettings* Settings = NewObject<UFormatterSettings>(GetTransientPackage());
	Settings->bUseProjectFormattingStyle = true;
	Settings->K2LayoutMode = EGraphFormatterK2LayoutMode::PreserveHumanLayout;

	const FGraphFormattingStyle Style = FGraphFormattingStyle::Load(*Settings);
	TestTrue(TEXT("checked-in project style parses"), Style.bIsValid);
	TestEqual(TEXT("project style selects canonical reflow"), Style.LayoutMode, EGraphFormatterK2LayoutMode::FullReflow);
	TestEqual(TEXT("project style requires one-cell execution gaps"), Style.MinimumColumnGapCells, 1);
	TestEqual(TEXT("project style requires one-cell provider gaps"), Style.MinimumProviderGapCells, 1);
	TestEqual(TEXT("project style requires four-cell subsection gaps"), Style.SubsectionGapCells, 4);
	TestFalse(TEXT("ordinary Format Graph does not silently add reroutes"), Style.bRouteWiresOnFormat);
	TestTrue(TEXT("project style requires an in-memory fixed point"), Style.bRequireFixedPoint);
	TestFalse(TEXT("formatting cannot insert semantic Sequence nodes"), Style.bAllowSequenceInsertion);

	Settings->bUseProjectFormattingStyle = false;
	const FGraphFormattingStyle UserStyle = FGraphFormattingStyle::Load(*Settings);
	TestTrue(TEXT("per-user fallback style remains valid"), UserStyle.bIsValid);
	TestEqual(
		TEXT("disabling project style retains the requested user layout mode"),
		UserStyle.LayoutMode,
		EGraphFormatterK2LayoutMode::PreserveHumanLayout
	);
	return true;
}
} // namespace GraphFormatter::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
