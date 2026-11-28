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

/** The execution node a pure provider's stack hangs from, following first consumers; scenarios have no shared inputs. */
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

			It(TEXT("Given two roots in the same lifecycle band when formatted then authored order is kept"),
			   [this]()
			   { TestTrue(TEXT("CustomB authored first"), Box(TEXT("CustomB")).Top < Box(TEXT("CustomA")).Top); });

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
				   Settings.bShiftSubsectionsForDataFlow = false;
				   Plan = BuildLayout(Snapshot, Settings);
				   TestTrue(TEXT("RemoveEvent at X 0"), NearlyEqual(Box(TEXT("RemoveEvent")).Left, 0.0));
				   TestFalse(TEXT("Create to Close runs backward"), RunsForward(TEXT("Create"), TEXT("Close")));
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
						   // R6 packs a stack's inputs a microgrid apart and starts it a microgrid below its node.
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
