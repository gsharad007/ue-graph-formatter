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
			It(TEXT("Given every rule at once when formatted then each node pair is one cell apart on some axis"),
			   [this]()
			   {
				   Format(MakeKitchenSinkScenario());
				   for (int32 Left = 0; Left < Snapshot.Nodes.Num(); ++Left)
				   {
					   for (int32 Right = Left + 1; Right < Snapshot.Nodes.Num(); ++Right)
					   {
						   const FBounds A = Box(*Snapshot.Nodes[Left].Key.Value);
						   const FBounds B = Box(*Snapshot.Nodes[Right].Key.Value);
						   const double HorizontalGap = FMath::Max(B.Left - A.Right, A.Left - B.Right);
						   const double VerticalGap = FMath::Max(B.Top - A.Bottom, A.Top - B.Bottom);
						   TestTrue(
							   *FString::Printf(
								   TEXT("%s and %s are separated by a full cell"),
								   *Snapshot.Nodes[Left].Key.Value,
								   *Snapshot.Nodes[Right].Key.Value
							   ),
							   FMath::Max(HorizontalGap, VerticalGap) + Tolerance >= Cell
						   );
					   }
				   }
			   });
		}
	);

	Describe(
		TEXT("R6 inputs stack left of their node below its wired rows"),
		[this]()
		{
			BeforeEach([this]() { Format(MakeInputStackScenario()); });

			It(TEXT("Given three inputs when formatted then they share one left edge"),
			   [this]()
			   {
				   TestTrue(TEXT("Self and A"), NearlyEqual(Box(TEXT("GetSelf")).Left, Box(TEXT("ValueA")).Left));
				   TestTrue(TEXT("A and B"), NearlyEqual(Box(TEXT("ValueA")).Left, Box(TEXT("ValueB")).Left));
			   });

			It(TEXT("Given three inputs when formatted then the column ends a full cell before the consumer"),
			   [this]()
			   {
				   const double ConsumerLeft = Box(TEXT("Call")).Left;
				   TestTrue(
					   TEXT("column gap"),
					   Box({ TEXT("GetSelf"), TEXT("ValueA"), TEXT("ValueB") }).Right + Cell <= ConsumerLeft + Tolerance
				   );
			   });

			It(TEXT("Given a self input when formatted then it starts on the first free cell row below the node's wired pins"),
			   [this]()
			   {
				   const double Offset = Box(TEXT("GetSelf")).Top - Box(TEXT("Call")).Top;
				   const FNodeSnapshot* Call = FindSnapshot(Snapshot, TEXT("Call"));
				   TestTrue(TEXT("below the last wired pin"), Offset > PortY(*Call, TEXT("In2")));
				   TestTrue(TEXT("on the consumer's cell rows"), IsOnGrid(Offset));
				   TestTrue(TEXT("the first such row"), Offset < PortY(*Call, TEXT("In2")) + Cell);
			   });

			It(TEXT("Given wires entering the node when formatted then no straight wire runs through an input node"),
			   [this]()
			   {
				   for (const FString& Hit : StraightWiresThroughNodes(Snapshot, Plan))
				   {
					   AddError(FString::Printf(TEXT("wire under node: %s"), *Hit));
				   }
			   });

			It(TEXT("Given an input shared by two nodes when formatted then it sits before the earliest one so no wire runs backward"),
			   [this]()
			   {
				   Format(MakeSharedInputScenario());
				   const FBounds Shared = Box(TEXT("Shared"));
				   TestTrue(TEXT("wire to Early runs forward"), Shared.Right <= Box(TEXT("Early")).Left + Tolerance);
				   TestTrue(TEXT("wire to Late runs forward"), Shared.Right <= Box(TEXT("Late")).Left + Tolerance);
			   });

			It(TEXT("Given every rule at once when formatted then no straight wire runs through any node"),
			   [this]()
			   {
				   Format(MakeKitchenSinkScenario());
				   for (const FString& Hit : StraightWiresThroughNodes(Snapshot, Plan))
				   {
					   AddError(FString::Printf(TEXT("wire under node: %s"), *Hit));
				   }
			   });

			It(TEXT("Given more inputs when formatted then they follow pin order downward on whole-cell rows"),
			   [this]()
			   {
				   const double ConsumerTop = Box(TEXT("Call")).Top;
				   TestTrue(TEXT("A below Self"), Box(TEXT("ValueA")).Top + Tolerance >= Box(TEXT("GetSelf")).Bottom + Cell);
				   TestTrue(TEXT("B below A"), Box(TEXT("ValueB")).Top + Tolerance >= Box(TEXT("ValueA")).Bottom + Cell);
				   TestTrue(TEXT("A row on the consumer's cell grid"), IsOnGrid(Box(TEXT("ValueA")).Top - ConsumerTop));
				   TestTrue(TEXT("B row on the consumer's cell grid"), IsOnGrid(Box(TEXT("ValueB")).Top - ConsumerTop));
			   });

			It(TEXT("Given a nested input when formatted then it stacks beside its own consumer by the same rule"),
			   [this]()
			   {
				   TestTrue(TEXT("A2 level with A"), NearlyEqual(Box(TEXT("ValueA2")).Top, Box(TEXT("ValueA")).Top));
				   TestTrue(
					   TEXT("A2 a cell left of A"), Box(TEXT("ValueA2")).Right + Cell <= Box(TEXT("ValueA")).Left + Tolerance
				   );
			   });

			It(TEXT("Given an earlier column when formatted then the input stack does not crowd it"),
			   [this]()
			   {
				   const FBounds Inputs = Box({ TEXT("GetSelf"), TEXT("ValueA"), TEXT("ValueA2"), TEXT("ValueB") });
				   TestTrue(TEXT("one cell after BeginPlay"), Inputs.Left + Tolerance >= Box(TEXT("BeginPlay")).Right + Cell);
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
