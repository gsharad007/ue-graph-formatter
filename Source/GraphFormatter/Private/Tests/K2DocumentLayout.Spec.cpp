/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2LayoutCore.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Tests/K2DocumentLayoutFixtures.h"

namespace GraphFormatter::K2Layout::DocumentRulesTests
{
BEGIN_DEFINE_SPEC(
	FK2DocumentLayoutSpec,
	"Project.Unit Tests.GraphFormatter.K2Layout.DocumentRules",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
FGraphSnapshot Snapshot;
FLayoutPlan Plan;

void Format(FGraphSnapshot InSnapshot)
{
	Snapshot = MoveTemp(InSnapshot);
	Plan = BuildLayout(Snapshot, MakeDocumentSettings());
	TestFalse(TEXT("the layout core accepts the scenario"), Plan.HasErrors());
}

FBounds Box(const TCHAR* Key) const { return NodeBounds(Snapshot, Plan, Key); }

FBounds Box(std::initializer_list<const TCHAR*> Keys) const { return UnionBounds(Snapshot, Plan, Keys); }

bool RunsForward(const TCHAR* Source, const TCHAR* Target) const
{ return Box(Source).Right + Cell <= Box(Target).Left + Tolerance; }

FString StackRoot(const FString& Key) const
{
	FString Current = Key;
	for (int32 Step = 0; Step < Snapshot.Nodes.Num() && IsPureProvider(Snapshot, Current); ++Step)
	{
		const FDataEdgeSnapshot* Out = Snapshot.DataEdges.FindByPredicate([&Current](const FDataEdgeSnapshot& Edge)
																		  { return Edge.Source.Node.Value == Current; });
		if (Out == nullptr) { break; }
		Current = Out->Target.Node.Value;
	}
	return Current;
}

bool SharesInputStack(const FString& A, const FString& B) const
{ return (IsPureProvider(Snapshot, A) || IsPureProvider(Snapshot, B)) && StackRoot(A) == StackRoot(B); }

void ExpectSubsectionSlices()
{
	TArray<FBounds> Bounds = ComponentBounds(Snapshot, Plan);
	Bounds.RemoveAll([](const FBounds& Candidate) { return !Candidate.IsValid(); });
	Bounds.Sort([](const FBounds& A, const FBounds& B) { return A.Top < B.Top; });
	for (int32 Index = 0; Index < Bounds.Num(); ++Index)
	{
		const FBounds& Current = Bounds[Index];
		TestTrue(
			*FString::Printf(TEXT("subsection %d starts on the document's left edge"), Index), NearlyEqual(Current.Left, 0.0)
		);
		TestTrue(*FString::Printf(TEXT("subsection %d top is on the major grid"), Index), IsOnGrid(Current.Top));
		if (Index == 0) { continue; }
		TestTrue(
			*FString::Printf(TEXT("subsection %d is at least four cells below the previous slice"), Index),
			Current.Top + Tolerance >= Bounds[Index - 1].Bottom + 4.0 * Cell
		);
	}
}
END_DEFINE_SPEC(FK2DocumentLayoutSpec)

void FK2DocumentLayoutSpec::Define()
{
	Describe(
		TEXT("R1 entry points flow left to right along the primary path"),
		[this]()
		{
			BeforeEach([this]() { Format(MakeStraightSpineScenario()); });

			It(TEXT("Given an event chain when formatted then each step is in a later column"),
			   [this]()
			   {
				   TestTrue(TEXT("BeginPlay before A"), Box(TEXT("BeginPlay")).Right < Box(TEXT("A")).Left);
				   TestTrue(TEXT("A before Branch"), Box(TEXT("A")).Right < Box(TEXT("Branch")).Left);
				   TestTrue(TEXT("Branch before T"), Box(TEXT("Branch")).Right < Box(TEXT("T")).Left);
				   TestTrue(
					   TEXT("both branch targets share a column"), NearlyEqual(Box(TEXT("T")).Left, Box(TEXT("F")).Left)
				   );
			   });

			It(TEXT("Given an event chain when formatted then primary execution wires are horizontal"),
			   [this]()
			   {
				   TestTrue(
					   TEXT("BeginPlay to A"), NearlyEqual(Box(TEXT("BeginPlay")).Top + 40.0, Box(TEXT("A")).Top + 28.0)
				   );
				   TestTrue(TEXT("A to Branch"), NearlyEqual(Box(TEXT("A")).Top + 28.0, Box(TEXT("Branch")).Top + 28.0));
				   TestTrue(TEXT("Branch true to T"), NearlyEqual(Box(TEXT("Branch")).Top + 28.0, Box(TEXT("T")).Top + 28.0));
			   });

			It(TEXT("Given a branch when formatted then the secondary output drops below the straight path"),
			   [this]() { TestTrue(TEXT("F below T"), Box(TEXT("F")).Top > Box(TEXT("T")).Bottom); });

			It(TEXT("Given the Lever_3 else-if chain when formatted then the chain is one straight line"),
			   [this]()
			   {
				   Format(MakeLeverChainScenario());
				   const auto ExpectStraight = [this](const TCHAR* From, const double FromPin, const TCHAR* To)
				   {
					   const double Out = Box(From).Top + FromPin;
					   const double In = Box(To).Top + 28.0;
					   TestTrue(
						   *FString::Printf(TEXT("%s to %s is straight (out %.0f, in %.0f)"), From, To, Out, In),
						   NearlyEqual(Out, In)
					   );
				   };
				   ExpectStraight(TEXT("Event"), 40.0, TEXT("Rotate"));
				   ExpectStraight(TEXT("Rotate"), 28.0, TEXT("B1"));
				   ExpectStraight(TEXT("B1"), 52.0, TEXT("B2"));
				   ExpectStraight(TEXT("B2"), 52.0, TEXT("B3"));
				   ExpectStraight(TEXT("B3"), 52.0, TEXT("B4"));
				   ExpectStraight(TEXT("B4"), 52.0, TEXT("B5"));
				   const bool bRelaxed = Plan.Diagnostics.ContainsByPredicate(
					   [](const FLayoutDiagnostic& Diagnostic)
					   { return Diagnostic.Code == EDiagnosticCode::AlignmentRejectedCrossings; }
				   );
				   TestFalse(TEXT("alignment blocks are kept"), bRelaxed);
			   });

			for (const EElseIfArmMerge ArmMerge : { EElseIfArmMerge::Separate, EElseIfArmMerge::IntoKnots })
				It(FString::Printf(
					   TEXT("Given an else-if chain with arms above%s when formatted then the chain is one straight line"),
					   ArmMerge == EElseIfArmMerge::IntoKnots ? TEXT(" merging into reroutes") : TEXT("")
				   ),
				   [this, ArmMerge]()
				   {
					   Format(MakeElseIfChainScenario(ArmMerge));
					   const auto ExpectStraight = [this](const TCHAR* From, const double FromPin, const TCHAR* To)
					   {
						   const double Out = Box(From).Top + FromPin;
						   const double In = Box(To).Top + 28.0;
						   TestTrue(
							   *FString::Printf(TEXT("%s to %s is straight (out %.0f, in %.0f)"), From, To, Out, In),
							   NearlyEqual(Out, In)
						   );
					   };
					   ExpectStraight(TEXT("BeginPlay"), 40.0, TEXT("A"));
					   ExpectStraight(TEXT("A"), 28.0, TEXT("B1"));
					   ExpectStraight(TEXT("B1"), 52.0, TEXT("B2"));
					   ExpectStraight(TEXT("B2"), 52.0, TEXT("B3"));
					   ExpectStraight(TEXT("B3"), 52.0, TEXT("End"));
					   for (const TCHAR* Arm : { TEXT("S1"), TEXT("S2"), TEXT("S3") })
					   {
						   TestTrue(
							   *FString::Printf(TEXT("%s is above the line"), Arm),
							   Box(Arm).Bottom <= Box(TEXT("B1")).Top + Tolerance
						   );
					   }
				   });

			It(TEXT("Given a statement with an unwired exec input when formatted then it sits one column before its reader"),
			   [this]()
			   {
				   const auto MakeScenario = []()
				   {
					   FGraphSnapshot Value;
					   Value.Nodes.Add(MakeRoot(TEXT("Event"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
					   Value.Nodes.Add(MakeStatement(TEXT("A"), FVector2D{ 300.0, 0.0 }));
					   Value.Nodes.Add(MakeStatement(TEXT("B"), FVector2D{ 600.0, 0.0 }));
					   Value.Nodes.Add(MakeStatement(TEXT("C"), FVector2D{ 900.0, 0.0 }));
					   Value.Nodes.Add(MakeStatement(TEXT("Join"), FVector2D{ 1200.0, 0.0 }));
					   Value.Nodes.Add(MakeStatement(TEXT("Loose"), FVector2D{ 0.0, 400.0 }));
					   AddExec(Value, TEXT("Event"), 0, TEXT("A"));
					   AddExec(Value, TEXT("A"), 0, TEXT("B"));
					   AddExec(Value, TEXT("B"), 0, TEXT("C"));
					   AddExec(Value, TEXT("C"), 0, TEXT("Join"));
					   AddExec(Value, TEXT("Loose"), 0, TEXT("Join"));
					   return Value;
				   };
				   Snapshot = MakeScenario();
				   FLayoutSettings Settings = MakeDocumentSettings();
				   Settings.bFloatingStartsBesideReader = true;
				   Plan = BuildLayout(Snapshot, Settings);
				   TestFalse(TEXT("the layout core accepts the scenario"), Plan.HasErrors());
				   TestTrue(TEXT("Loose in C's column"), NearlyEqual(Box(TEXT("Loose")).Left, Box(TEXT("C")).Left));
				   TestTrue(TEXT("Loose before Join"), RunsForward(TEXT("Loose"), TEXT("Join")));

				   Settings.bFloatingStartsBesideReader = false;
				   Plan = BuildLayout(Snapshot, Settings);
				   TestTrue(
					   TEXT("rule off: Loose in the entry column"),
					   NearlyEqual(Box(TEXT("Loose")).Left, Box(TEXT("Event")).Left)
				   );
			   });
		}
	);

	Describe(
		TEXT("R2 subsections follow lifecycle order"),
		[this]()
		{
			BeforeEach([this]() { Format(MakeLifecycleScenario()); });

			It(TEXT("Given roots authored End then Custom then Tick then Begin when formatted then Begin Tick Events End read top to bottom"),
			   [this]()
			   {
				   TestTrue(TEXT("BeginPlay above Tick"), Box(TEXT("BeginPlay")).Top < Box(TEXT("Tick")).Top);
				   TestTrue(TEXT("Tick above custom events"), Box(TEXT("Tick")).Top < Box(TEXT("CustomB")).Top);
				   TestTrue(TEXT("custom events above EndPlay"), Box(TEXT("CustomA")).Top < Box(TEXT("EndPlay")).Top);
			   });

			It(TEXT("Given two roots in the same lifecycle band when formatted then they read in entry-name order"),
			   [this]()
			   {
				   TestTrue(
					   TEXT("CustomA above CustomB although CustomB is authored first"),
					   Box(TEXT("CustomA")).Top < Box(TEXT("CustomB")).Top
				   );
			   });

			It(TEXT("Given several subsections when formatted then every root starts in the same column"),
			   [this]()
			   {
				   for (const TCHAR* Root :
						{ TEXT("BeginPlay"), TEXT("Tick"), TEXT("CustomA"), TEXT("CustomB"), TEXT("EndPlay") })
				   {
					   TestTrue(*FString::Printf(TEXT("%s at X 0"), Root), NearlyEqual(Box(Root).Left, 0.0));
				   }
			   });
		}
	);

	Describe(
		TEXT("R3 each subsection owns a grid aligned horizontal slice"),
		[this]()
		{
			It(TEXT("Given five one-statement subsections when formatted then slices are left aligned grid aligned and four cells apart"),
			   [this]()
			   {
				   Format(MakeLifecycleScenario());
				   ExpectSubsectionSlices();
			   });

			It(TEXT("Given subsections with providers and branches when formatted then complete bounds obey the same slice rules"),
			   [this]()
			   {
				   Format(MakeKitchenSinkScenario());
				   ExpectSubsectionSlices();
			   });
		}
	);

	Describe(
		TEXT("R3 subsections shift right of data they read from other subsections"),
		[this]()
		{
			It(TEXT("Given a subsection that reads a value from an earlier one when formatted then its reader starts a cell after the source"),
			   [this]()
			   {
				   Format(MakeCrossSubsectionScenario());
				   TestTrue(TEXT("Create to Close runs forward"), RunsForward(TEXT("Create"), TEXT("Close")));
			   });

			It(TEXT("Given a shifted subsection when formatted then the plan names the value that moved it"),
			   [this]()
			   {
				   Format(MakeCrossSubsectionScenario());
				   const FLayoutDiagnostic* Shift = Plan.Diagnostics.FindByPredicate(
					   [](const FLayoutDiagnostic& Diagnostic)
					   {
						   return Diagnostic.Code == EDiagnosticCode::SubsectionShiftedForDataFlow
							   && Diagnostic.SubjectKey == TEXT("RemoveEvent");
					   }
				   );
				   if (!TestNotNull(TEXT("a shift diagnostic for RemoveEvent"), Shift)) { return; }
				   TestTrue(TEXT("names the reader"), Shift->Message.Contains(TEXT("'Close'")));
				   TestTrue(TEXT("names the source"), Shift->Message.Contains(TEXT("'Create'")));
				   TestEqual(TEXT("information only"), Shift->Severity, EDiagnosticSeverity::Information);
			   });

			It(TEXT("Given a chain across three subsections when formatted then every shift accumulates"),
			   [this]()
			   {
				   Format(MakeCrossSubsectionScenario());
				   TestTrue(TEXT("Close to Use runs forward"), RunsForward(TEXT("Close"), TEXT("Use")));
			   });

			It(TEXT("Given shifted subsections when formatted then each slice still starts on the major grid four cells apart"),
			   [this]()
			   {
				   Format(MakeCrossSubsectionScenario());
				   TArray<FBounds> Bounds = ComponentBounds(Snapshot, Plan);
				   Bounds.Sort([](const FBounds& A, const FBounds& B) { return A.Top < B.Top; });
				   for (int32 Index = 0; Index < Bounds.Num(); ++Index)
				   {
					   TestTrue(*FString::Printf(TEXT("slice %d left on grid"), Index), IsOnGrid(Bounds[Index].Left));
					   TestTrue(*FString::Printf(TEXT("slice %d top on grid"), Index), IsOnGrid(Bounds[Index].Top));
					   if (Index == 0) { continue; }
					   TestTrue(
						   *FString::Printf(TEXT("slice %d four cells below"), Index),
						   Bounds[Index].Top + Tolerance >= Bounds[Index - 1].Bottom + 4.0 * Cell
					   );
				   }
			   });

			It(TEXT("Given an earlier subsection that only provides data when formatted then it stays at the origin"),
			   [this]()
			   {
				   Format(MakeCrossSubsectionScenario());
				   TestTrue(TEXT("CreateEvent X"), NearlyEqual(Box(TEXT("CreateEvent")).Left, 0.0));
				   TestTrue(TEXT("CreateEvent Y"), NearlyEqual(Box(TEXT("CreateEvent")).Top, 0.0));
			   });

			It(TEXT("Given two subsections that read from each other when formatted then only the wire pointing up the page may run backward"),
			   [this]()
			   {
				   Format(MakeSubsectionLoopScenario());
				   TestTrue(TEXT("First feeds Second forward"), RunsForward(TEXT("First.Give"), TEXT("Second.Take")));
				   TestTrue(TEXT("First stays at the origin"), NearlyEqual(Box(TEXT("First")).Left, 0.0));
				   TestFalse(
					   TEXT("the loop-closing wire is left backward"), RunsForward(TEXT("Second.Give"), TEXT("First.Take"))
				   );
			   });

			It(TEXT("Given a loop when formatted twice then the layout is a fixed point"),
			   [this]()
			   {
				   Format(MakeSubsectionLoopScenario());
				   const FLayoutPlan First = Plan;
				   Format(WithPlanAsAuthored(Snapshot, First));
				   for (const FPlannedNodePosition& Node : First.Nodes)
				   {
					   const FPlannedNodePosition* Again = FindNode(Plan, *Node.Node.Value);
					   TestTrue(
						   *FString::Printf(TEXT("%s does not move"), *Node.Node.Value),
						   Again != nullptr && Again->Position.Equals(Node.Position, Tolerance)
					   );
				   }
			   });

			It(TEXT("Given the first subsection reads from a later one when formatted then the first subsection shifts and the document still starts at the origin"),
			   [this]()
			   {
				   Format(MakeUpwardDataScenario());
				   TestTrue(TEXT("Produce to Read runs forward"), RunsForward(TEXT("Produce"), TEXT("Read")));
				   TestTrue(TEXT("BeginPlay stays above Tick"), Box(TEXT("BeginPlay")).Top < Box(TEXT("Tick")).Top);
				   TestTrue(TEXT("Tick takes the left edge"), NearlyEqual(Box(TEXT("Tick")).Left, 0.0));
				   TestTrue(TEXT("BeginPlay takes the top edge"), NearlyEqual(Box(TEXT("BeginPlay")).Top, 0.0));
			   });

			It(TEXT("Given the rule switched off when formatted then every subsection keeps the shared left edge"),
			   [this]()
			   {
				   Snapshot = MakeCrossSubsectionScenario();
				   FLayoutSettings Settings = MakeDocumentSettings();
				   Settings.bEventGroupDataFlowShiftsRight = false;
				   Plan = BuildLayout(Snapshot, Settings);
				   TestTrue(TEXT("RemoveEvent at X 0"), NearlyEqual(Box(TEXT("RemoveEvent")).Left, 0.0));
				   TestFalse(TEXT("Create to Close runs backward"), RunsForward(TEXT("Create"), TEXT("Close")));
			   });
		}
	);

	Describe(
		TEXT("R3 with a minimum gap subsections start on the next subsection-gap line"),
		[this]()
		{
			const auto FormatLifecycle = [this](const int32 MinimumGapCells, const double BeginBodyHeight)
			{
				Snapshot = MakeLifecycleScenario();
				if (FNodeSnapshot* Body = Snapshot.Nodes.FindByPredicate([](const FNodeSnapshot& Node)
																		 { return Node.Key.Value == TEXT("BeginBody"); }))
				{
					Body->Size.Y = BeginBodyHeight;
				}
				FLayoutSettings Settings = MakeDocumentSettings();
				Settings.EventGroupMinGapCells = MinimumGapCells;
				Plan = BuildLayout(Snapshot, Settings);
				TestFalse(TEXT("the layout core accepts the scenario"), Plan.HasErrors());
			};

			It(TEXT("Given a two-cell minimum when formatted then every later slice starts on a four-cell line at least two cells below the previous one"),
			   [this, FormatLifecycle]()
			   {
				   FormatLifecycle(2, 112.0);
				   TArray<FBounds> Bounds = ComponentBounds(Snapshot, Plan);
				   Bounds.RemoveAll([](const FBounds& Candidate) { return !Candidate.IsValid(); });
				   Bounds.Sort([](const FBounds& A, const FBounds& B) { return A.Top < B.Top; });
				   TestEqual(TEXT("five slices"), Bounds.Num(), 5);
				   for (int32 Index = 1; Index < Bounds.Num(); ++Index)
				   {
					   TestTrue(
						   *FString::Printf(TEXT("slice %d top on a four-cell line"), Index),
						   IsOnGrid(Bounds[Index].Top, 4.0 * Cell)
					   );
					   const double Gap = Bounds[Index].Top - Bounds[Index - 1].Bottom;
					   TestTrue(
						   *FString::Printf(TEXT("slice %d at least two cells below"), Index), Gap + Tolerance >= 2.0 * Cell
					   );
					   TestTrue(*FString::Printf(TEXT("slice %d on the first such line"), Index), Gap < 6.0 * Cell);
				   }
			   });

			It(TEXT("Given the first subsection grows into its free space when formatted then no later slice moves"),
			   [this, FormatLifecycle]()
			   {
				   FormatLifecycle(2, 112.0);
				   const double TickTop = Box(TEXT("Tick")).Top;
				   const double EndTop = Box(TEXT("EndPlay")).Top;
				   FormatLifecycle(2, 200.0);
				   TestTrue(TEXT("Tick does not move"), NearlyEqual(Box(TEXT("Tick")).Top, TickTop));
				   TestTrue(TEXT("EndPlay does not move"), NearlyEqual(Box(TEXT("EndPlay")).Top, EndTop));

				   FormatLifecycle(0, 112.0);
				   const double FixedTickTop = Box(TEXT("Tick")).Top;
				   FormatLifecycle(0, 200.0);
				   TestTrue(TEXT("with a fixed gap Tick moves down"), Box(TEXT("Tick")).Top > FixedTickTop + Tolerance);
			   });

			It(TEXT("Given the first subsection grows past its free space when formatted then later slices move one four-cell step"),
			   [this, FormatLifecycle]()
			   {
				   FormatLifecycle(2, 112.0);
				   const double TickTop = Box(TEXT("Tick")).Top;
				   FormatLifecycle(2, 112.0 + 4.0 * Cell);
				   TestTrue(TEXT("Tick moves one step"), NearlyEqual(Box(TEXT("Tick")).Top, TickTop + 4.0 * Cell));
			   });
		}
	);

	Describe(
		TEXT("R3 bound events keep the shared left edge"),
		[this]()
		{
			const auto MakeBoundScenario = []()
			{
				FGraphSnapshot Value;
				Value.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
				Value.Nodes.Add(MakeStatement(TEXT("A"), FVector2D{ 300.0, 0.0 }));
				Value.Nodes.Add(MakeStatement(TEXT("B"), FVector2D{ 600.0, 0.0 }));
				Value.Nodes.Add(MakeStatement(TEXT("Bind"), FVector2D{ 900.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
				FNodeSnapshot Event = MakeRoot(TEXT("OnDone"), EntryPointPriority::Event, FVector2D{ 0.0, 600.0 });
				FPortSnapshot Delegate = MakePort(TEXT("Out"), EPortDirection::Output, EPortKind::Data, 64.0, 1);
				Delegate.bDelegate = true;
				Event.Ports.Add(Delegate);
				Value.Nodes.Add(MoveTemp(Event));
				Value.Nodes.Add(MakeStatement(TEXT("Handle"), FVector2D{ 300.0, 600.0 }));
				AddExec(Value, TEXT("BeginPlay"), 0, TEXT("A"));
				AddExec(Value, TEXT("A"), 0, TEXT("B"));
				AddExec(Value, TEXT("B"), 0, TEXT("Bind"));
				AddExec(Value, TEXT("OnDone"), 0, TEXT("Handle"));
				AddData(Value, TEXT("OnDone"), TEXT("Bind"), 0);
				return Value;
			};
			enum class EBoundEventColumn : uint8
			{
				Origin,
				BeforeBinder
			};
			const auto FormatBound = [this, MakeBoundScenario](const EBoundEventColumn Column)
			{
				Snapshot = MakeBoundScenario();
				FLayoutSettings Settings = MakeDocumentSettings();
				Settings.bBoundEventsFollowBinder = true;
				Settings.bBoundEventsBeforeBinder = Column == EBoundEventColumn::BeforeBinder;
				Plan = BuildLayout(Snapshot, Settings);
				TestFalse(TEXT("the layout core accepts the scenario"), Plan.HasErrors());
			};

			It(TEXT("Given a bound event read after its binder when formatted then it starts at the origin column"),
			   [this, FormatBound]()
			   {
				   FormatBound(EBoundEventColumn::Origin);
				   TestTrue(TEXT("OnDone below BeginPlay"), Box(TEXT("OnDone")).Top > Box(TEXT("BeginPlay")).Top);
				   TestTrue(TEXT("OnDone at X 0"), NearlyEqual(Box(TEXT("OnDone")).Left, 0.0));
				   TestTrue(TEXT("BeginPlay at X 0"), NearlyEqual(Box(TEXT("BeginPlay")).Left, 0.0));
			   });

			It(TEXT("Given BoundEventColumn BeforeBinder when formatted then the bound event ends one cell left of the Bind node"),
			   [this, FormatBound]()
			   {
				   FormatBound(EBoundEventColumn::BeforeBinder);
				   TestTrue(TEXT("OnDone moved right"), Box(TEXT("OnDone")).Left > Tolerance);
				   TestTrue(TEXT("OnDone ends left of Bind"), Box(TEXT("OnDone")).Right <= Box(TEXT("Bind")).Left + Tolerance);
				   TestTrue(
					   TEXT("OnDone ends at most a cell before Bind"),
					   Box(TEXT("OnDone")).Right + Cell + Tolerance >= Box(TEXT("Bind")).Left
				   );
				   TestTrue(TEXT("BeginPlay at X 0"), NearlyEqual(Box(TEXT("BeginPlay")).Left, 0.0));
			   });

			It(TEXT("Given a wide bound event before its binder when formatted then the binder keeps the origin column"),
			   [this]()
			   {
				   const auto Scenario = []()
				   {
					   FGraphSnapshot Value;
					   FNodeSnapshot Event = MakeRoot(
						   TEXT("Alpha"), EntryPointPriority::Event, FVector2D{ 0.0, 0.0 }, 1, FVector2D{ 448.0, 96.0 }
					   );
					   FPortSnapshot Delegate = MakePort(TEXT("Out"), EPortDirection::Output, EPortKind::Data, 64.0, 1);
					   Delegate.bDelegate = true;
					   Event.Ports.Add(Delegate);
					   Value.Nodes.Add(MoveTemp(Event));
					   Value.Nodes.Add(MakeStatement(TEXT("Handle"), FVector2D{ 600.0, 0.0 }));
					   Value.Nodes.Add(MakeRoot(TEXT("Zed"), EntryPointPriority::Event, FVector2D{ 0.0, 600.0 }));
					   Value.Nodes.Add(
						   MakeStatement(TEXT("Bind"), FVector2D{ 300.0, 600.0 }, FVector2D{ 224.0, 112.0 }, 1, 1)
					   );
					   AddExec(Value, TEXT("Alpha"), 0, TEXT("Handle"));
					   AddExec(Value, TEXT("Zed"), 0, TEXT("Bind"));
					   AddData(Value, TEXT("Alpha"), TEXT("Bind"), 0);
					   return Value;
				   };
				   Snapshot = Scenario();
				   FLayoutSettings Settings = MakeDocumentSettings();
				   Plan = BuildLayout(Snapshot, Settings);
				   TestFalse(TEXT("the layout core accepts the scenario"), Plan.HasErrors());
				   TestTrue(TEXT("Alpha above Zed"), Box(TEXT("Alpha")).Top < Box(TEXT("Zed")).Top);
				   TestTrue(TEXT("Zed at X 0"), NearlyEqual(Box(TEXT("Zed")).Left, 0.0));

				   Settings.bBoundEventsBeforeBinder = true;
				   Plan = BuildLayout(Snapshot, Settings);
				   TestTrue(TEXT("BeforeBinder: Zed moves right of Alpha"), Box(TEXT("Zed")).Left > Tolerance);
			   });
		}
	);

	Describe(
		TEXT("R4 the document starts at the origin"),
		[this]()
		{
			BeforeEach([this]() { Format(MakeKitchenSinkScenario()); });

			It(TEXT("Given any graph when formatted then the first root's top left is the origin"),
			   [this]()
			   {
				   TestTrue(TEXT("BeginPlay X"), NearlyEqual(Box(TEXT("BeginPlay")).Left, 0.0));
				   TestTrue(TEXT("BeginPlay Y"), NearlyEqual(Box(TEXT("BeginPlay")).Top, 0.0));
			   });

			It(TEXT("Given any graph when formatted then no node lies left of or above the origin"),
			   [this]()
			   {
				   FBounds All;
				   for (const FBounds& Bounds : ComponentBounds(Snapshot, Plan))
				   {
					   All.Expand(Bounds);
				   }
				   TestTrue(TEXT("left edge"), NearlyEqual(All.Left, 0.0));
				   TestTrue(TEXT("top edge"), NearlyEqual(All.Top, 0.0));
			   });
		}
	);

	Describe(
		TEXT("R5 nodes keep at least one grid cell of space"),
		[this]()
		{
			It(TEXT("Given every rule at once when formatted then each node pair outside one input stack is one cell apart on some axis"),
			   [this]()
			   {
				   Format(MakeKitchenSinkScenario());
				   for (int32 Left = 0; Left < Snapshot.Nodes.Num(); ++Left)
				   {
					   for (int32 Right = Left + 1; Right < Snapshot.Nodes.Num(); ++Right)
					   {
						   const FString& LeftKey = Snapshot.Nodes[Left].Key.Value;
						   const FString& RightKey = Snapshot.Nodes[Right].Key.Value;
						   const FBounds A = Box(*LeftKey);
						   const FBounds B = Box(*RightKey);
						   const double HorizontalGap = FMath::Max(B.Left - A.Right, A.Left - B.Right);
						   const double VerticalGap = FMath::Max(B.Top - A.Bottom, A.Top - B.Bottom);
						   const bool bSameStack = SharesInputStack(LeftKey, RightKey);
						   const double Required = bSameStack ? Microgrid : Cell;
						   TestTrue(
							   *FString::Printf(TEXT("%s and %s are separated by %.0f units"), *LeftKey, *RightKey, Required),
							   FMath::Max(HorizontalGap, VerticalGap) + Tolerance >= Required
						   );
					   }
				   }
			   });
		}
	);

	Describe(
		TEXT("R6 inputs stack below their node left-aligned with it"),
		[this]()
		{
			BeforeEach([this]() { Format(MakeInputStackScenario()); });

			It(TEXT("Given inputs when formatted then the first sits on the first grid line below its node at the node's left edge"),
			   [this]()
			   {
				   const FBounds Call = Box(TEXT("Call"));
				   const FBounds Self = Box(TEXT("GetSelf"));
				   TestTrue(TEXT("left-aligned with the node"), NearlyEqual(Self.Left, Call.Left));
				   TestTrue(
					   TEXT("first grid line at least a microgrid below the node"),
					   NearlyEqual(Self.Top - Call.Top, NextGridLineBelow(Call.Bottom - Call.Top))
				   );
			   });

			It(TEXT("Given inputs too wide to share a row when formatted then each starts a row at the node's left edge"),
			   [this]()
			   {
				   const double ConsumerLeft = Box(TEXT("Call")).Left;
				   TestTrue(TEXT("A at the node's left edge"), NearlyEqual(Box(TEXT("ValueA")).Left, ConsumerLeft));
				   TestTrue(TEXT("B at the node's left edge"), NearlyEqual(Box(TEXT("ValueB")).Left, ConsumerLeft));
			   });

			It(TEXT("Given more inputs when formatted then they follow pin order downward on the next grid lines"),
			   [this]()
			   {
				   const double ConsumerTop = Box(TEXT("Call")).Top;
				   const FBounds Self = Box(TEXT("GetSelf"));
				   const FBounds A = Box({ TEXT("ValueA"), TEXT("ValueA2") });
				   TestTrue(
					   TEXT("A on the first grid line below Self"),
					   NearlyEqual(A.Top - ConsumerTop, NextGridLineBelow(Self.Bottom - ConsumerTop))
				   );
				   TestTrue(
					   TEXT("B on the first grid line below A and its own input"),
					   NearlyEqual(Box(TEXT("ValueB")).Top - ConsumerTop, NextGridLineBelow(A.Bottom - ConsumerTop))
				   );
			   });

			It(TEXT("Given a nested input when formatted then it stacks below its own consumer by the same rule"),
			   [this]()
			   {
				   const FBounds A = Box(TEXT("ValueA"));
				   const FBounds A2 = Box(TEXT("ValueA2"));
				   TestTrue(TEXT("A2 at A's left edge"), NearlyEqual(A2.Left, A.Left));
				   TestTrue(
					   TEXT("A2 on the first grid line below A"),
					   NearlyEqual(A2.Top - A.Top, NextGridLineBelow(A.Bottom - A.Top))
				   );
			   });

			It(TEXT("Given an earlier column when formatted then the input stack does not crowd it"),
			   [this]()
			   {
				   const FBounds Inputs = Box({ TEXT("GetSelf"), TEXT("ValueA"), TEXT("ValueA2"), TEXT("ValueB") });
				   TestTrue(TEXT("one cell after BeginPlay"), Inputs.Left + Tolerance >= Box(TEXT("BeginPlay")).Right + Cell);
			   });

			It(TEXT("Given small inputs when formatted then they share a grid row a microgrid apart until the row is full"),
			   [this]()
			   {
				   Format(MakeRowPackingScenario());
				   const FBounds Call = Box(TEXT("Call"));
				   const FBounds P0 = Box(TEXT("P0"));
				   const FBounds P1 = Box(TEXT("P1"));
				   const FBounds P2 = Box(TEXT("P2"));
				   const FBounds P3 = Box(TEXT("P3"));
				   TestTrue(TEXT("P0 at the node's left edge"), NearlyEqual(P0.Left, Call.Left));
				   TestTrue(TEXT("P1 a microgrid after P0"), NearlyEqual(P1.Left, P0.Right + Microgrid));
				   TestTrue(TEXT("P2 a microgrid after P1"), NearlyEqual(P2.Left, P1.Right + Microgrid));
				   TestTrue(TEXT("P0 P1 P2 share a row"), NearlyEqual(P0.Top, P1.Top) && NearlyEqual(P1.Top, P2.Top));
				   TestTrue(TEXT("the row stays inside the node's column"), P2.Right <= Call.Right + Tolerance);
				   TestTrue(TEXT("P3 starts the next row at the node's left edge"), NearlyEqual(P3.Left, Call.Left));
				   TestTrue(
					   TEXT("P3 on the first grid line below the row"),
					   NearlyEqual(P3.Top - Call.Top, NextGridLineBelow(P0.Bottom - Call.Top))
				   );
			   });

			It(TEXT("Given an input wider than its node when formatted then the next column clears the input"),
			   [this]()
			   {
				   Format(MakeWideInputScenario());
				   TestTrue(TEXT("Wide at Call's left edge"), NearlyEqual(Box(TEXT("Wide")).Left, Box(TEXT("Call")).Left));
				   TestTrue(
					   TEXT("Next a cell after Wide"), Box(TEXT("Wide")).Right + Cell <= Box(TEXT("Next")).Left + Tolerance
				   );
			   });

			It(TEXT("Given an input shared by two nodes when formatted then it sits below the earliest one"),
			   [this]()
			   {
				   Format(MakeSharedInputScenario());
				   const FBounds Shared = Box(TEXT("Shared"));
				   const FBounds Early = Box(TEXT("Early"));
				   TestTrue(TEXT("at Early's left edge"), NearlyEqual(Shared.Left, Early.Left));
				   TestTrue(TEXT("below Early"), Shared.Top >= Early.Bottom + Microgrid - Tolerance);
			   });

			It(TEXT("Given an input read only by other inputs when formatted then it stacks with the earliest one"),
			   [this]()
			   {
				   Format(MakeInputOnlySharedScenario());
				   const FBounds Light = Box(TEXT("Light"));
				   const FBounds Reader = Box(TEXT("ZReadEarly"));
				   TestTrue(TEXT("left-aligned with the earlier reader"), NearlyEqual(Light.Left, Reader.Left));
				   TestTrue(TEXT("below the earlier reader"), Light.Top >= Reader.Bottom + Microgrid - Tolerance);
				   TestTrue(TEXT("left of Late"), Light.Right + Cell <= Box(TEXT("Late")).Left + Tolerance);
				   const FLayoutPlan Second = BuildLayout(WithPlanAsAuthored(Snapshot, Plan), MakeDocumentSettings());
				   const FPlannedNodePosition* Again = FindNode(Second, TEXT("Light"));
				   const FPlannedNodePosition* First = FindNode(Plan, TEXT("Light"));
				   TestTrue(
					   TEXT("press two keeps it"),
					   Again != nullptr && First != nullptr && Again->Position.Equals(First->Position, Tolerance)
				   );
			   });

			It(TEXT("Given an input read late directly and early through another input when formatted then the early reader wins"),
			   [this]()
			   {
				   Format(MakeIndirectEarlierReaderScenario());
				   const FBounds Mesh = Box(TEXT("Mesh"));
				   const FBounds Check = Box(TEXT("Check"));
				   TestTrue(TEXT("Check stacks with Early"), NearlyEqual(Check.Left, Box(TEXT("Early")).Left));
				   TestTrue(TEXT("left-aligned with Check"), NearlyEqual(Mesh.Left, Check.Left));
				   TestTrue(TEXT("below Check"), Mesh.Top >= Check.Bottom + Microgrid - Tolerance);
				   TestTrue(TEXT("left of Late"), Mesh.Right + Cell <= Box(TEXT("Late")).Left + Tolerance);
			   });

			It(TEXT("Given every rule at once when formatted then no straight non-input wire runs through any node"),
			   [this]()
			   {
				   Format(MakeKitchenSinkScenario());
				   for (const FString& Hit : StraightWiresThroughNodes(Snapshot, Plan))
				   {
					   AddError(FString::Printf(TEXT("wire under node: %s"), *Hit));
				   }
			   });

			It(TEXT("Given a formatted stack when formatted again then nothing moves"),
			   [this]()
			   {
				   const FLayoutPlan Second = BuildLayout(WithPlanAsAuthored(Snapshot, Plan), MakeDocumentSettings());
				   for (const FPlannedNodePosition& Node : Plan.Nodes)
				   {
					   const FPlannedNodePosition* Again = FindNode(Second, *Node.Node.Value);
					   TestTrue(
						   *FString::Printf(TEXT("%s stays put"), *Node.Node.Value),
						   Again != nullptr && Again->Position.Equals(Node.Position, Tolerance)
					   );
				   }
			   });
		}
	);

	Describe(
		TEXT("R6 Target inputs stack above their node"),
		[this]()
		{
			BeforeEach([this]() { Format(MakeTargetInputScenario()); });

			It(TEXT("Given a Target input when formatted then it sits above its node at the node's left edge"),
			   [this]()
			   {
				   const FBounds Call = Box(TEXT("Call"));
				   const FBounds Child = Box(TEXT("GetChild"));
				   TestTrue(TEXT("left-aligned with the node"), NearlyEqual(Child.Left, Call.Left));
				   TestTrue(TEXT("at least a microgrid above the node"), Child.Bottom + Microgrid <= Call.Top + Tolerance);
			   });

			It(TEXT("Given a Target input with its own inputs when formatted then the whole block is above the node, top on a grid line"),
			   [this]()
			   {
				   const FBounds Call = Box(TEXT("Call"));
				   const FBounds Block = Box({ TEXT("GetChild"), TEXT("GetComponent"), TEXT("Index") });
				   TestTrue(TEXT("block above the node"), Block.Bottom + Microgrid <= Call.Top + Tolerance);
				   TestTrue(TEXT("block top on a grid line from the node top"), IsOnGrid(Call.Top - Block.Top));
				   TestTrue(
					   TEXT("the input's own Target input is above it"),
					   Box(TEXT("GetComponent")).Bottom + Microgrid <= Box(TEXT("GetChild")).Top + Tolerance
				   );
				   TestTrue(
					   TEXT("the input's ordinary input continues upward too"),
					   Box(TEXT("Index")).Bottom + Microgrid <= Box(TEXT("GetComponent")).Top + Tolerance
				   );
				   TestTrue(
					   TEXT("upward rows are left-aligned with their reader"),
					   NearlyEqual(Box(TEXT("Index")).Left, Box(TEXT("GetChild")).Left)
						   && NearlyEqual(Box(TEXT("GetComponent")).Left, Box(TEXT("GetChild")).Left)
				   );
			   });

			It(TEXT("Given a Target input of an input below the node when formatted then it continues downward"),
			   [this]()
			   {
				   const FBounds Value = Box(TEXT("Value"));
				   const FBounds Owner = Box(TEXT("ValueOwner"));
				   TestTrue(TEXT("below its reader"), Owner.Top >= Value.Bottom + Microgrid - Tolerance);
				   TestTrue(TEXT("left-aligned with its reader"), NearlyEqual(Owner.Left, Value.Left));
			   });

			It(TEXT("Given an ordinary input beside a Target input when formatted then it stays on the first grid line below"),
			   [this]()
			   {
				   const FBounds Call = Box(TEXT("Call"));
				   const FBounds Value = Box(TEXT("Value"));
				   TestTrue(TEXT("left-aligned with the node"), NearlyEqual(Value.Left, Call.Left));
				   TestTrue(
					   TEXT("first grid line below the node"),
					   NearlyEqual(Value.Top - Call.Top, NextGridLineBelow(Call.Bottom - Call.Top))
				   );
			   });

			It(TEXT("Given a Target input shared by a later node when formatted then it is above that node too"),
			   [this]()
			   {
				   TestTrue(TEXT("above Next"), Box(TEXT("GetChild")).Bottom <= Box(TEXT("Next")).Top + Tolerance);
				   TestTrue(
					   TEXT("placed with its earliest reader"),
					   NearlyEqual(Box(TEXT("GetChild")).Left, Box(TEXT("Call")).Left)
				   );
			   });

			It(TEXT("Given a whole-graph format when formatted then nothing sits above the origin"),
			   [this]()
			   {
				   for (const FBounds& Bounds : ComponentBounds(Snapshot, Plan))
				   {
					   TestTrue(TEXT("top at the origin"), NearlyEqual(Bounds.Top, 0.0));
				   }
			   });

			It(TEXT("Given Target inputs on a branch arm when formatted then no nodes overlap and the arm clears the slice above"),
			   [this]()
			   {
				   for (const FGraphSnapshot& Scenario : { MakeTargetInputScenario(), MakeBranchTargetInputScenario() })
				   {
					   Format(Scenario);
					   for (int32 A = 0; A < Snapshot.Nodes.Num(); ++A)
					   {
						   for (int32 B = A + 1; B < Snapshot.Nodes.Num(); ++B)
						   {
							   const FBounds First = Box(*Snapshot.Nodes[A].Key.Value);
							   const FBounds Second = Box(*Snapshot.Nodes[B].Key.Value);
							   const bool bOverlap = First.Left < Second.Right - Tolerance
												  && First.Right > Second.Left + Tolerance
												  && First.Top < Second.Bottom - Tolerance
												  && First.Bottom > Second.Top + Tolerance;
							   TestFalse(
								   *FString::Printf(
									   TEXT("%s overlaps %s"), *Snapshot.Nodes[A].Key.Value, *Snapshot.Nodes[B].Key.Value
								   ),
								   bOverlap
							   );
						   }
					   }
				   }
				   const FBounds Upper = Box({ TEXT("T1"), TEXT("TInput") });
				   const FBounds Lower = Box({ TEXT("F1"), TEXT("FTarget") });
				   TestTrue(
					   TEXT("FTarget above F1"), Box(TEXT("FTarget")).Bottom + Microgrid <= Box(TEXT("F1")).Top + Tolerance
				   );
				   TestTrue(
					   TEXT("lower slice four cells below the upper slice"), Lower.Top + Tolerance >= Upper.Bottom + 4.0 * Cell
				   );
			   });

			It(TEXT("Given a formatted Target stack when formatted again then nothing moves"),
			   [this]()
			   {
				   for (const FGraphSnapshot& Scenario : { MakeTargetInputScenario(), MakeBranchTargetInputScenario() })
				   {
					   Format(Scenario);
					   const FLayoutPlan Second = BuildLayout(WithPlanAsAuthored(Snapshot, Plan), MakeDocumentSettings());
					   for (const FPlannedNodePosition& Node : Plan.Nodes)
					   {
						   const FPlannedNodePosition* Again = FindNode(Second, *Node.Node.Value);
						   TestTrue(
							   *FString::Printf(TEXT("%s stays put"), *Node.Node.Value),
							   Again != nullptr && Again->Position.Equals(Node.Position, Tolerance)
						   );
					   }
				   }
			   });
		}
	);

	Describe(
		TEXT("R7 branches and sequences use subsection slices"),
		[this]()
		{
			It(TEXT("Given a tall true path when formatted then the false slice starts four cells below the whole true slice"),
			   [this]()
			   {
				   Format(MakeBranchSliceScenario());
				   const FBounds TrueSlice = Box({ TEXT("Branch"), TEXT("T1"), TEXT("T2") });
				   const FBounds FalseSlice = Box({ TEXT("F1"), TEXT("FInput") });
				   TestTrue(TEXT("four cells below"), FalseSlice.Top + Tolerance >= TrueSlice.Bottom + 4.0 * Cell);
				   TestTrue(TEXT("false slice top on the major grid"), IsOnGrid(FalseSlice.Top));
				   TestTrue(
					   TEXT("true path stays straight"),
					   NearlyEqual(Box(TEXT("Branch")).Top + 28.0, Box(TEXT("T1")).Top + 28.0)
				   );
			   });

			for (const ELoopEntry Entry : { ELoopEntry::Included, ELoopEntry::Omitted })
				It(FString::Printf(
					   TEXT("Given a branch after a loop%s when formatted then the false slice clears the whole true slice"),
					   Entry == ELoopEntry::Included ? TEXT("") : TEXT(" selected without its entry")
				   ),
				   [this, Entry]()
				   {
					   Format(MakeLoopThenBranchScenario(Entry));
					   const FBounds TrueSlice = Box({ TEXT("Branch"), TEXT("T1"), TEXT("T2") });
					   const FBounds FalseSlice = Box({ TEXT("F1"), TEXT("FInput") });
					   TestTrue(TEXT("four cells below"), FalseSlice.Top + Tolerance >= TrueSlice.Bottom + 4.0 * Cell);
					   TestTrue(TEXT("false slice top on the major grid"), IsOnGrid(FalseSlice.Top));
				   });

			It(TEXT("Given a branch inside a sequence when formatted then inner and outer slices are both separated"),
			   [this]()
			   {
				   Format(MakeNestedSliceScenario());
				   const FBounds InnerTrue = Box({ TEXT("Inner"), TEXT("A1") });
				   const FBounds Then0 = Box({ TEXT("Sequence"), TEXT("Inner"), TEXT("A1"), TEXT("A2") });
				   TestTrue(
					   TEXT("A2 below the inner true slice"), Box(TEXT("A2")).Top + Tolerance >= InnerTrue.Bottom + 4.0 * Cell
				   );
				   TestTrue(
					   TEXT("B1 below the whole Then 0 slice"), Box(TEXT("B1")).Top + Tolerance >= Then0.Bottom + 4.0 * Cell
				   );
				   TestTrue(TEXT("A2 on grid"), IsOnGrid(Box(TEXT("A2")).Top));
				   TestTrue(TEXT("B1 on grid"), IsOnGrid(Box(TEXT("B1")).Top));
			   });

			It(TEXT("Given branches that rejoin when formatted then the merge stays on the straight primary slice"),
			   [this]()
			   {
				   Format(MakeMergeScenario());
				   TestTrue(
					   TEXT("merge straight after T1"), NearlyEqual(Box(TEXT("T1")).Top + 28.0, Box(TEXT("Merge")).Top + 28.0)
				   );
				   TestTrue(
					   TEXT("F1 below the primary slice including the merge"),
					   Box(TEXT("F1")).Top + Tolerance >= Box({ TEXT("Branch"), TEXT("T1"), TEXT("Merge") }).Bottom + 4.0 * Cell
				   );
			   });

			enum class EUpperArmComment : uint8
			{
				Absent,
				Present
			};
			const auto MakeInterlockScenario = [](const EUpperArmComment UpperArmComment)
			{
				FGraphSnapshot Value;
				Value.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
				Value.Nodes.Add(MakeStatement(TEXT("Branch"), FVector2D{ 300.0, 0.0 }, FVector2D{ 176.0, 96.0 }, 2));
				Value.Nodes.Add(MakeStatement(TEXT("A"), FVector2D{ 600.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
				Value.Nodes.Add(MakeStatement(TEXT("B"), FVector2D{ 900.0, 0.0 }));
				Value.Nodes.Add(MakeStatement(TEXT("C"), FVector2D{ 600.0, 600.0 }));
				FNodeSnapshot D = MakeStatement(TEXT("D"), FVector2D{ 900.0, 600.0 }, FVector2D{ 224.0, 112.0 }, 1, 1);
				MarkSelfTarget(D, TEXT("In0"));
				Value.Nodes.Add(MoveTemp(D));
				Value.Nodes.Add(MakeProvider(TEXT("AInput"), FVector2D{ 400.0, 300.0 }, FVector2D{ 160.0, 320.0 }));
				Value.Nodes.Add(MakeProvider(TEXT("DTarget"), FVector2D{ 700.0, 400.0 }, FVector2D{ 160.0, 320.0 }));
				AddExec(Value, TEXT("BeginPlay"), 0, TEXT("Branch"));
				AddExec(Value, TEXT("Branch"), 0, TEXT("A"));
				AddExec(Value, TEXT("A"), 0, TEXT("B"));
				AddExec(Value, TEXT("Branch"), 1, TEXT("C"));
				AddExec(Value, TEXT("C"), 0, TEXT("D"));
				AddData(Value, TEXT("AInput"), TEXT("A"), 0);
				AddData(Value, TEXT("DTarget"), TEXT("D"), 0);
				if (UpperArmComment == EUpperArmComment::Present)
				{
					FCommentGroupSnapshot& Group = Value.CommentGroups.AddDefaulted_GetRef();
					Group.Members = { FNodeKey{ FString{ TEXT("A") } },
									  FNodeKey{ FString{ TEXT("AInput") } },
									  FNodeKey{ FString{ TEXT("B") } } };
				}
				return Value;
			};
			const auto PackingName = [](const EBranchSlicePacking Packing)
			{ return Packing == EBranchSlicePacking::ColumnsAndWires ? TEXT("columns and wires") : TEXT("columns"); };
			const auto FitSettings = [](const EBranchSlicePacking Fit, const double CommentPadding)
			{
				FLayoutSettings Settings = MakeDocumentSettings();
				Settings.BranchPathGapCells = 2;
				Settings.bBranchSlicesClearOverlapOnly = true;
				Settings.BranchSlicePacking = Fit;
				Settings.CommentPadding = CommentPadding;
				return Settings;
			};
			for (const EBranchSlicePacking Fit : { EBranchSlicePacking::ColumnsAndWires, EBranchSlicePacking::Columns })
				It(FString::Printf(
					   TEXT("Given arms whose inputs sit in different columns when fitted by pieces (%s) then the inputs share rows and nothing overlaps"),
					   PackingName(Fit)
				   ),
				   [this, Fit, MakeInterlockScenario, FitSettings]()
				   {
					   Snapshot = MakeInterlockScenario(EUpperArmComment::Absent);
					   const FLayoutSettings Settings = FitSettings(Fit, 0.0);
					   Plan = BuildLayout(Snapshot, Settings);
					   TestFalse(TEXT("the layout core accepts the scenario"), Plan.HasErrors());
					   for (int32 A = 0; A < Snapshot.Nodes.Num(); ++A)
					   {
						   for (int32 B = A + 1; B < Snapshot.Nodes.Num(); ++B)
						   {
							   const FBounds First = Box(*Snapshot.Nodes[A].Key.Value);
							   const FBounds Second = Box(*Snapshot.Nodes[B].Key.Value);
							   TestFalse(
								   *FString::Printf(
									   TEXT("%s overlaps %s"), *Snapshot.Nodes[A].Key.Value, *Snapshot.Nodes[B].Key.Value
								   ),
								   First.Left < Second.Right - Tolerance && First.Right > Second.Left + Tolerance
									   && First.Top < Second.Bottom - Tolerance && First.Bottom > Second.Top + Tolerance
							   );
						   }
					   }
					   TestTrue(TEXT("A to B straight"), NearlyEqual(Box(TEXT("A")).Top, Box(TEXT("B")).Top));
					   TestTrue(TEXT("C to D straight"), NearlyEqual(Box(TEXT("C")).Top, Box(TEXT("D")).Top));
					   TestTrue(
						   TEXT("C two cells below AInput"),
						   Box(TEXT("C")).Top + Tolerance >= Box(TEXT("AInput")).Bottom + 2.0 * Cell
					   );
					   TestTrue(
						   TEXT("DTarget two cells below B"),
						   Box(TEXT("DTarget")).Top + Tolerance >= Box(TEXT("B")).Bottom + 2.0 * Cell
					   );
					   TestTrue(
						   TEXT("DTarget and AInput share rows"),
						   Box(TEXT("DTarget")).Top < Box(TEXT("AInput")).Bottom - Tolerance
					   );
					   const FLayoutPlan Whole = BuildLayout(Snapshot, FitSettings(EBranchSlicePacking::WholeSlice, 0.0));
					   TestTrue(
						   TEXT("rule off: DTarget clears the whole upper arm"),
						   NodeBounds(Snapshot, Whole, TEXT("DTarget")).Top + Tolerance
							   >= NodeBounds(Snapshot, Whole, TEXT("AInput")).Bottom + 2.0 * Cell
					   );
					   TestTrue(
						   TEXT("the fitted lower arm is higher"),
						   Box(TEXT("C")).Top < NodeBounds(Snapshot, Whole, TEXT("C")).Top - Tolerance
					   );
					   const FLayoutPlan Again = BuildLayout(WithPlanAsAuthored(Snapshot, Plan), Settings);
					   for (const FPlannedNodePosition& Node : Plan.Nodes)
					   {
						   const FPlannedNodePosition* Moved = FindNode(Again, *Node.Node.Value);
						   TestTrue(
							   *FString::Printf(TEXT("%s stays put on a second format"), *Node.Node.Value),
							   Moved != nullptr && Moved->Position.Equals(Node.Position, Tolerance)
						   );
					   }
				   });

			for (const EBranchSlicePacking Fit : { EBranchSlicePacking::ColumnsAndWires, EBranchSlicePacking::Columns })
				It(FString::Printf(
					   TEXT("Given a comment over the upper arm when fitted by pieces (%s) then the lower arm clears the comment box"),
					   PackingName(Fit)
				   ),
				   [this, Fit, MakeInterlockScenario, FitSettings]()
				   {
					   Snapshot = MakeInterlockScenario(EUpperArmComment::Present);
					   Plan = BuildLayout(Snapshot, FitSettings(Fit, 64.0));
					   TestFalse(TEXT("the layout core accepts the scenario"), Plan.HasErrors());
					   TestTrue(
						   TEXT("DTarget two cells below the comment box"),
						   Box(TEXT("DTarget")).Top + Tolerance >= Box(TEXT("AInput")).Bottom + 64.0 + 2.0 * Cell
					   );
				   });
		}
	);

	Describe(
		TEXT("C1 a comment's data-only island stays beside its members"),
		[this]()
		{
			enum class ELooseReader : uint8
			{
				None,
				NonMember
			};
			const auto MakeScenario = [](const ELooseReader LooseReader)
			{
				FGraphSnapshot Scenario;
				Scenario.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
				Scenario.Nodes.Add(MakeRoot(TEXT("Tick"), EntryPointPriority::Tick, FVector2D{ 0.0, 2000.0 }));
				Scenario.Nodes.Add(MakeStatement(TEXT("TickBody"), FVector2D{ 400.0, 2000.0 }));
				AddExec(Scenario, TEXT("Tick"), 0, TEXT("TickBody"));
				const TCHAR* Chain[] = { TEXT("A"), TEXT("B"), TEXT("Apply"), TEXT("Destroy") };
				const TCHAR* Previous = TEXT("BeginPlay");
				for (int32 Index = 0; Index < UE_ARRAY_COUNT(Chain); ++Index)
				{
					Scenario.Nodes.Add(
						MakeStatement(Chain[Index], FVector2D{ 400.0 * (Index + 1), 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1)
					);
					AddExec(Scenario, Previous, 0, Chain[Index]);
					Previous = Chain[Index];
				}
				for (const TCHAR* Reader : { TEXT("A"), TEXT("B"), TEXT("Apply") })
				{
					const FString Input = FString(Reader) + TEXT("Input");
					Scenario.Nodes.Add(MakeProvider(*Input, FVector2D{ 0.0, 600.0 }, FVector2D{ 160.0, 192.0 }));
					AddData(Scenario, *Input, Reader, 0);
				}
				Scenario.Nodes.Add(MakeProvider(TEXT("Loose"), FVector2D{ -900.0, 3000.0 }, FVector2D{ 160.0, 64.0 }, 1));
				if (LooseReader == ELooseReader::NonMember)
				{
					Scenario.Nodes.Add(
						MakeProvider(TEXT("LooseReader"), FVector2D{ -600.0, 3000.0 }, FVector2D{ 160.0, 64.0 }, 1)
					);
					AddData(Scenario, TEXT("Loose"), TEXT("LooseReader"), 0);
				}
				FCommentGroupSnapshot& Group = Scenario.CommentGroups.AddDefaulted_GetRef();
				for (const TCHAR* Member : { TEXT("Apply"), TEXT("ApplyInput"), TEXT("Destroy"), TEXT("Loose") })
				{
					Group.Members.Add(FNodeKey{ FString{ Member } });
				}
				return Scenario;
			};

			It(TEXT("Given an unconnected comment member when formatted then the comment's member bounds enclose no other node"),
			   [this, MakeScenario]()
			   {
				   Format(MakeScenario(ELooseReader::None));
				   const FPlannedNodePosition* Loose = FindNode(Plan, TEXT("Loose"));
				   const FPlannedNodePosition* Apply = FindNode(Plan, TEXT("Apply"));
				   if (!TestNotNull(TEXT("Loose planned"), Loose) || !TestNotNull(TEXT("Apply planned"), Apply))
				   {
					   return;
				   }
				   TestEqual(TEXT("Loose joins its comment's subsection"), Loose->ComponentIndex, Apply->ComponentIndex);
				   FBounds Comment = Box({ TEXT("Apply"), TEXT("ApplyInput"), TEXT("Destroy"), TEXT("Loose") });
				   Comment = FBounds{ Comment.Left - 64.0, Comment.Top - 64.0, Comment.Right + 64.0, Comment.Bottom + 64.0 };
				   for (const TCHAR* Other :
						{ TEXT("BeginPlay"), TEXT("A"), TEXT("AInput"), TEXT("B"), TEXT("BInput"), TEXT("Tick"), TEXT("TickBody") })
				   {
					   const FBounds Node = Box(Other);
					   TestFalse(
						   *FString::Printf(TEXT("the padded comment does not enclose %s"), Other),
						   Node.Left < Comment.Right && Node.Right > Comment.Left && Node.Top < Comment.Bottom
							   && Node.Bottom > Comment.Top
					   );
				   }
				   TestTrue(
					   TEXT("Loose is on the major grid"),
					   IsOnGrid(Box(TEXT("Loose")).Left) && IsOnGrid(Box(TEXT("Loose")).Top)
				   );
				   ExpectSubsectionSlices();
				   const FLayoutPlan Second = BuildLayout(WithPlanAsAuthored(Snapshot, Plan), MakeDocumentSettings());
				   const FPlannedNodePosition* Again = FindNode(Second, TEXT("Loose"));
				   TestTrue(
					   TEXT("a second press keeps Loose in place"),
					   Again != nullptr && Again->Position.Equals(Loose->Position, Tolerance)
				   );
			   });

			It(TEXT("Given an island that also holds a non-member when formatted then it keeps its own slice"),
			   [this, MakeScenario]()
			   {
				   Format(MakeScenario(ELooseReader::NonMember));
				   const FPlannedNodePosition* Loose = FindNode(Plan, TEXT("Loose"));
				   const FPlannedNodePosition* Apply = FindNode(Plan, TEXT("Apply"));
				   if (!TestNotNull(TEXT("Loose planned"), Loose) || !TestNotNull(TEXT("Apply planned"), Apply))
				   {
					   return;
				   }
				   TestNotEqual(TEXT("Loose stays in its own island"), Loose->ComponentIndex, Apply->ComponentIndex);
				   ExpectSubsectionSlices();
			   });
		}
	);

	Describe(
		TEXT("C1 branch slices keep comment boxes apart"),
		[this]()
		{
			const auto MakeScenario = []()
			{
				FGraphSnapshot Scenario = MakeBranchSliceScenario();
				FCommentGroupSnapshot& Upper = Scenario.CommentGroups.AddDefaulted_GetRef();
				Upper.Members = { FNodeKey{ FString{ TEXT("T1") } }, FNodeKey{ FString{ TEXT("T2") } } };
				FCommentGroupSnapshot& Lower = Scenario.CommentGroups.AddDefaulted_GetRef();
				Lower.Members = { FNodeKey{ FString{ TEXT("F1") } }, FNodeKey{ FString{ TEXT("FInput") } } };
				return Scenario;
			};
			enum class ESliceClearance : uint8
			{
				WholeSlice,
				OverlapOnly
			};
			const auto FormatWith = [this](const ESliceClearance Clearance, const double CommentPadding)
			{
				FLayoutSettings Settings = MakeDocumentSettings();
				Settings.BranchPathGapCells = 1;
				Settings.bBranchSlicesClearOverlapOnly = Clearance == ESliceClearance::OverlapOnly;
				Settings.CommentPadding = CommentPadding;
				return BuildLayout(Snapshot, Settings);
			};
			const auto CommentBox = [this](const FLayoutPlan& Layout, std::initializer_list<const TCHAR*> Members)
			{
				const FBounds Bounds = UnionBounds(Snapshot, Layout, Members);
				return FBounds{ Bounds.Left - 64.0, Bounds.Top - 64.0, Bounds.Right + 64.0, Bounds.Bottom + 64.0 };
			};
			const auto Touch = [](const FBounds& A, const FBounds& B)
			{ return A.Left <= B.Right && B.Left <= A.Right && A.Top <= B.Bottom && B.Top <= A.Bottom; };
			const auto ExpectApart = [this, FormatWith, CommentBox, Touch](const ESliceClearance Clearance)
			{
				const FLayoutPlan Without = FormatWith(Clearance, 0.0);
				const FBounds UpperWithout = CommentBox(Without, { TEXT("T1"), TEXT("T2") });
				const FBounds LowerWithout = CommentBox(Without, { TEXT("F1"), TEXT("FInput") });
				TestTrue(
					TEXT("precondition: without the comment margin the boxes are less than one cell apart"),
					Touch(UpperWithout, LowerWithout) || LowerWithout.Top < UpperWithout.Bottom + Cell - Tolerance
				);
				Plan = FormatWith(Clearance, 64.0);
				TestFalse(TEXT("the layout core accepts the scenario"), Plan.HasErrors());
				const FBounds Upper = CommentBox(Plan, { TEXT("T1"), TEXT("T2") });
				const FBounds Lower = CommentBox(Plan, { TEXT("F1"), TEXT("FInput") });
				TestFalse(TEXT("the comment boxes are apart"), Touch(Upper, Lower));
				TestTrue(TEXT("the boxes are at least one cell apart"), Lower.Top + Tolerance >= Upper.Bottom + Cell);
				TestTrue(TEXT("F1 on grid"), IsOnGrid(Box(TEXT("F1")).Top));
				const FLayoutSettings Settings = [Clearance]()
				{
					FLayoutSettings Value = MakeDocumentSettings();
					Value.BranchPathGapCells = 1;
					Value.bBranchSlicesClearOverlapOnly = Clearance == ESliceClearance::OverlapOnly;
					Value.CommentPadding = 64.0;
					return Value;
				}();
				const FLayoutPlan Second = BuildLayout(WithPlanAsAuthored(Snapshot, Plan), Settings);
				const FPlannedNodePosition* First = FindNode(Plan, TEXT("F1"));
				const FPlannedNodePosition* Again = FindNode(Second, TEXT("F1"));
				TestTrue(
					TEXT("a second press keeps F1 in place"),
					First != nullptr && Again != nullptr && Again->Position.Equals(First->Position, Tolerance)
				);
			};

			It(TEXT("Given two arms in different comments when slices are one cell apart then the comment boxes do not touch"),
			   [this, MakeScenario, ExpectApart]()
			   {
				   Snapshot = MakeScenario();
				   ExpectApart(ESliceClearance::WholeSlice);
			   });

			It(TEXT("Given an arm that clears only overlapping nodes when it sits under another comment then it moves below that comment's box"),
			   [this, MakeScenario, ExpectApart]()
			   {
				   Snapshot = MakeScenario();
				   ExpectApart(ESliceClearance::OverlapOnly);
				   const FBounds Upper = UnionBounds(Snapshot, Plan, { TEXT("T1"), TEXT("T2") });
				   TestTrue(TEXT("F1 is below T2, not beside it"), Box(TEXT("F1")).Top + Tolerance >= Upper.Bottom + 64.0);
			   });

			It(TEXT("Given both arms in one comment when formatted then the slices stay one cell apart"),
			   [this, FormatWith]()
			   {
				   Snapshot = MakeBranchSliceScenario();
				   FCommentGroupSnapshot& Shared = Snapshot.CommentGroups.AddDefaulted_GetRef();
				   for (const TCHAR* Member : { TEXT("T1"), TEXT("T2"), TEXT("F1"), TEXT("FInput") })
				   {
					   Shared.Members.Add(FNodeKey{ FString{ Member } });
				   }
				   const FLayoutPlan Without = FormatWith(ESliceClearance::WholeSlice, 0.0);
				   Plan = FormatWith(ESliceClearance::WholeSlice, 64.0);
				   const FPlannedNodePosition* Before = FindNode(Without, TEXT("F1"));
				   const FPlannedNodePosition* After = FindNode(Plan, TEXT("F1"));
				   TestTrue(
					   TEXT("one shared comment adds no space"),
					   Before != nullptr && After != nullptr && After->Position.Equals(Before->Position, Tolerance)
				   );
			   });
		}
	);

	Describe(
		TEXT("R8 reroutes align to spanned columns"),
		[this]()
		{
			It(TEXT("Given an execution wire spanning two columns when formatted then it has a waypoint at each spanned input and output edge"),
			   [this]()
			   {
				   Format(MakeLongEdgeScenario());
				   const FString EdgeKey = TEXT("Sequence.Then1->C");
				   const FPlannedEdgeRoute* Route =
					   Plan.ExecutionRoutes.FindByPredicate([&EdgeKey](const FPlannedEdgeRoute& Candidate)
															{ return Candidate.Edge.Value == EdgeKey; });
				   if (!TestNotNull(TEXT("the long edge has a planned route"), Route)) { return; }
				   if (!TestEqual(TEXT("two waypoints per spanned column"), Route->Waypoints.Num(), 4)) { return; }
				   TestTrue(
					   TEXT("first reroute at the next node's input edge"),
					   NearlyEqual(Route->Waypoints[0].X, Box(TEXT("A")).Left)
				   );
				   TestTrue(TEXT("then at A's output edge"), NearlyEqual(Route->Waypoints[1].X, Box(TEXT("A")).Right));
				   TestTrue(TEXT("then at B's input edge"), NearlyEqual(Route->Waypoints[2].X, Box(TEXT("B")).Left));
				   TestTrue(TEXT("then at B's output edge"), NearlyEqual(Route->Waypoints[3].X, Box(TEXT("B")).Right));
				   for (const FVector2D& Waypoint : Route->Waypoints)
				   {
					   TestTrue(TEXT("one straight lane"), NearlyEqual(Waypoint.Y, Route->Waypoints[0].Y));
				   }
			   });

			xIt(TEXT("Given a data wire spanning columns when routed then it gets the same column-edge reroutes (router follow-up F3)"),
				[]() { });
		}
	);
}
} // namespace GraphFormatter::K2Layout::DocumentRulesTests

#endif
