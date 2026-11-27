/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2LayoutCore.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Reverse.h"
#include "Misc/AutomationTest.h"
#include "Tests/K2DocumentLayoutFixtures.h"

namespace GraphFormatter::K2Layout::DocumentRulesTests
{
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2DocumentEntryPointPriorityTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.DocumentRulesUnit.EntryPointPriority",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2DocumentEntryPointPriorityTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	struct FCase
	{
		EEntryPointKind Kind;
		const TCHAR* Member;
		int32 MinimumBand;
		int32 MaximumBand;
	};
	const FCase Cases[] = {
		{ EEntryPointKind::FunctionEntry, TEXT(""),                         EntryPointPriority::FunctionEntry, EntryPointPriority::FunctionEntry },
		{ EEntryPointKind::OverrideEvent,
         TEXT("OnInitialized"),
         EntryPointPriority::Initialize,
         EntryPointPriority::BeginPlay - 1																									   },
		{ EEntryPointKind::OverrideEvent,
         TEXT("PreConstruct"),
         EntryPointPriority::Initialize,
         EntryPointPriority::BeginPlay - 1																									   },
		{ EEntryPointKind::OverrideEvent, TEXT("Construct"),                EntryPointPriority::Initialize,    EntryPointPriority::BeginPlay - 1 },
		{ EEntryPointKind::OverrideEvent,
         TEXT("BlueprintInitializeAnimation"),
         EntryPointPriority::Initialize,
         EntryPointPriority::BeginPlay - 1																									   },
		{ EEntryPointKind::OverrideEvent, TEXT("ReceiveBeginPlay"),         EntryPointPriority::BeginPlay,     EntryPointPriority::BeginPlay     },
		{ EEntryPointKind::OverrideEvent, TEXT("receivebeginplay"),         EntryPointPriority::BeginPlay,     EntryPointPriority::BeginPlay     },
		{ EEntryPointKind::OverrideEvent, TEXT("BlueprintBeginPlay"),       EntryPointPriority::BeginPlay,     EntryPointPriority::BeginPlay     },
		{ EEntryPointKind::OverrideEvent, TEXT("ReceiveTick"),              EntryPointPriority::Tick,          EntryPointPriority::Tick          },
		{ EEntryPointKind::OverrideEvent, TEXT("Tick"),                     EntryPointPriority::Tick,          EntryPointPriority::Tick          },
		{ EEntryPointKind::OverrideEvent, TEXT("BlueprintUpdateAnimation"), EntryPointPriority::Tick,          EntryPointPriority::Tick          },
		{ EEntryPointKind::OverrideEvent, TEXT("ReceiveActorBeginOverlap"), EntryPointPriority::Event,         EntryPointPriority::Event         },
		{ EEntryPointKind::OverrideEvent, TEXT("ReceiveEndPlay"),           EntryPointPriority::End,           MAX_int32                         },
		{ EEntryPointKind::OverrideEvent, TEXT("Destruct"),                 EntryPointPriority::End,           MAX_int32                         },
		{ EEntryPointKind::OverrideEvent, TEXT("ReceiveDestroyed"),         EntryPointPriority::End,           MAX_int32                         },
		{ EEntryPointKind::CustomEvent,   TEXT("ReceiveTick"),              EntryPointPriority::Event,         EntryPointPriority::Event         },
		{ EEntryPointKind::Other,         TEXT("ReceiveBeginPlay"),         EntryPointPriority::Event,         EntryPointPriority::Event         },
		{ EEntryPointKind::None,          TEXT(""),                         EntryPointPriority::Event,         EntryPointPriority::Event         },
	};
	for (const FCase& Case : Cases)
	{
		const int32 Priority = ResolveEntryPointPriority(Case.Kind, Case.Member);
		TestTrue(
			*FString::Printf(
				TEXT("kind %d member '%s' -> %d is in [%d, %d]"),
				static_cast<int32>(Case.Kind),
				Case.Member,
				Priority,
				Case.MinimumBand,
				Case.MaximumBand
			),
			Priority >= Case.MinimumBand && Priority <= Case.MaximumBand
		);
	}
	TestTrue(
		TEXT("widget initialization keeps its runtime order"),
		ResolveEntryPointPriority(EEntryPointKind::OverrideEvent, TEXT("OnInitialized"))
				< ResolveEntryPointPriority(EEntryPointKind::OverrideEvent, TEXT("PreConstruct"))
			&& ResolveEntryPointPriority(EEntryPointKind::OverrideEvent, TEXT("PreConstruct"))
				   < ResolveEntryPointPriority(EEntryPointKind::OverrideEvent, TEXT("Construct"))
	);
	TestTrue(
		TEXT("EndPlay precedes Destroyed"),
		ResolveEntryPointPriority(EEntryPointKind::OverrideEvent, TEXT("ReceiveEndPlay"))
			< ResolveEntryPointPriority(EEntryPointKind::OverrideEvent, TEXT("ReceiveDestroyed"))
	);
	return true;
}

namespace
{
bool PositionsMatch(FAutomationTestBase& Test, const TCHAR* Context, const FLayoutPlan& Expected, const FLayoutPlan& Actual)
{
	bool bMatch =
		Test.TestEqual(*FString::Printf(TEXT("%s: node count"), Context), Actual.Nodes.Num(), Expected.Nodes.Num());
	for (const FPlannedNodePosition& Node : Expected.Nodes)
	{
		const FPlannedNodePosition* Other = FindNode(Actual, *Node.Node.Value);
		const bool bSame = Other != nullptr && Other->Position.Equals(Node.Position, Tolerance);
		bMatch &= Test.TestTrue(
			*FString::Printf(
				TEXT("%s: '%s' position %s (component %d) vs %s (component %d)"),
				Context,
				*Node.Node.Value,
				*Node.Position.ToString(),
				Node.ComponentIndex,
				Other != nullptr ? *Other->Position.ToString() : TEXT("missing"),
				Other != nullptr ? Other->ComponentIndex : INDEX_NONE
			),
			bSame
		);
	}
	return bMatch;
}

FGraphSnapshot Reversed(FGraphSnapshot Snapshot)
{
	Algo::Reverse(Snapshot.Nodes);
	Algo::Reverse(Snapshot.ExecutionEdges);
	Algo::Reverse(Snapshot.DataEdges);
	return Snapshot;
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2DocumentFixedPointTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.DocumentRulesUnit.FixedPointAndDeterminism",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2DocumentFixedPointTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FLayoutSettings Settings = MakeDocumentSettings();
	struct FScenario
	{
		const TCHAR* Name;
		FGraphSnapshot Snapshot;
	};
	const FScenario Scenarios[] = {
		{ TEXT("kitchen sink"),  MakeKitchenSinkScenario() },
        { TEXT("lifecycle"),     MakeLifecycleScenario()   },
		{ TEXT("nested slices"), MakeNestedSliceScenario() },
        { TEXT("merge"),         MakeMergeScenario()       },
		{ TEXT("long edge"),     MakeLongEdgeScenario()    },
	};
	for (const FScenario& Scenario : Scenarios)
	{
		const FLayoutPlan First = BuildLayout(Scenario.Snapshot, Settings);
		TestFalse(*FString::Printf(TEXT("%s: valid"), Scenario.Name), First.HasErrors());
		PositionsMatch(
			*this,
			*FString::Printf(TEXT("%s: second pass is a fixed point"), Scenario.Name),
			First,
			BuildLayout(WithPlanAsAuthored(Scenario.Snapshot, First), Settings)
		);
		PositionsMatch(
			*this,
			*FString::Printf(TEXT("%s: insertion order does not matter"), Scenario.Name),
			First,
			BuildLayout(Reversed(Scenario.Snapshot), Settings)
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2DocumentColumnExtentsTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.DocumentRulesUnit.ColumnExtentsForRouting",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2DocumentColumnExtentsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot Snapshot = MakeLongEdgeScenario();
	const FLayoutPlan Plan = BuildLayout(Snapshot, MakeDocumentSettings());
	const auto FindColumn = [&Plan](const double Left)
	{
		return Plan.Columns.FindByPredicate([Left](const FPlannedColumn& Column)
											{ return FMath::IsNearlyEqual(Column.Left, Left, Tolerance); });
	};
	for (const TCHAR* Key : { TEXT("BeginPlay"), TEXT("Sequence"), TEXT("A"), TEXT("B"), TEXT("C") })
	{
		const FBounds Node = NodeBounds(Snapshot, Plan, Key);
		const FPlannedColumn* Column = FindColumn(Node.Left);
		if (!TestNotNull(*FString::Printf(TEXT("%s has a column"), Key), Column)) { continue; }
		TestTrue(*FString::Printf(TEXT("%s column ends at its widest node"), Key), Column->Right + Tolerance >= Node.Right);
		TestEqual(
			*FString::Printf(TEXT("%s column component"), Key), Column->ComponentIndex, FindNode(Plan, Key)->ComponentIndex
		);
	}

	FLayoutSettings Off = MakeDocumentSettings();
	Off.bColumnEdgeRouteWaypoints = false;
	TestEqual(TEXT("no extents without the switch"), BuildLayout(Snapshot, Off).Columns.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2DocumentRulesOffTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.DocumentRulesUnit.SwitchesOffKeepLegacyProviderSides",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2DocumentRulesOffTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FLayoutSettings Settings = MakeDocumentSettings();
	Settings.bStackInputsFromConsumerTop = false;
	const FGraphSnapshot Snapshot = MakeInputStackScenario();
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	TestTrue(
		TEXT("without the switch the first input keeps the legacy above-the-consumer shelf"),
		NodeBounds(Snapshot, Plan, TEXT("GetSelf")).Bottom <= NodeBounds(Snapshot, Plan, TEXT("Call")).Top + Tolerance
	);
	return true;
}
} // namespace GraphFormatter::K2Layout::DocumentRulesTests

#endif
