/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2RerouteRouter.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "K2Node_Knot.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

namespace GraphFormatter::K2::ColumnRerouteTests
{
// Two columns sit between a source at X 0 and a destination at X 900. Column A owns X 200..400
// and has a node below the lane; column B owns X 550..700 and has a node above it.
const FVector2D ColumnA{ 200.0, 400.0 };
const FVector2D ColumnB{ 550.0, 700.0 };
const FBox2D NodeInColumnA{
	FVector2D{ 200.0, 200.0 },
    FVector2D{ 400.0, 300.0 }
};
const FBox2D NodeInColumnB{
	FVector2D{ 550.0, -100.0 },
    FVector2D{ 700.0, 0.0    }
};

BEGIN_DEFINE_SPEC(
	FK2ColumnRerouteSpec,
	"Project.Unit Tests.GraphFormatter.K2Routing.ColumnReroutes",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
UEdGraph* Graph{ nullptr };
UK2Node_Knot* Source{ nullptr };
UK2Node_Knot* Destination{ nullptr };
UK2Node_Knot* ObstacleA{ nullptr };
UK2Node_Knot* ObstacleB{ nullptr };
FRerouteSettings Settings;
TArray<FRerouteObstacle> Obstacles;

UK2Node_Knot* AddKnot(const FVector2D Position)
{
	FGraphNodeCreator<UK2Node_Knot> Creator(*Graph);
	UK2Node_Knot* Knot = Creator.CreateNode(false);
	Knot->NodePosX = FMath::RoundToInt(Position.X);
	Knot->NodePosY = FMath::RoundToInt(Position.Y);
	Creator.Finalize();
	return Knot;
}

FRerouteEdge MakeEdge(const FVector2D OutputAnchor, const FVector2D InputAnchor) const
{
	FRerouteEdge Edge;
	Edge.OutputPin = Source->GetOutputPin();
	Edge.InputPin = Destination->GetInputPin();
	Edge.OutputAnchor = OutputAnchor;
	Edge.InputAnchor = InputAnchor;
	Edge.StableKey = TEXT("Column.LogicalEdge");
	Edge.bExecution = false;
	Edge.RankSpan = 1;
	Edge.ColumnSpans = { ColumnA, ColumnB };
	return Edge;
}

FReroutePlan PlanEdge(const FRerouteEdge& Edge) const
{
	const TSet<UEdGraphNode*> Scope{ Edge.OutputPin->GetOwningNode(), Edge.InputPin->GetOwningNode() };
	return FK2RerouteRouter::Plan(MakeArrayView(&Edge, 1), Obstacles, Scope, Settings, 16.0);
}

/**
 * A wire from a knot right of both columns back to a knot left of them. Both endpoint knots are
 * obstacles, so a lane on the endpoints' own row would pass through them.
 */
FRerouteEdge MakeBackwardEdge()
{
	UK2Node_Knot* Late = AddKnot(FVector2D{ 900.0, 88.0 });
	UK2Node_Knot* Early = AddKnot(FVector2D{ -42.0, 88.0 });
	const UEdGraphSchema_K2* Schema = Cast<UEdGraphSchema_K2>(Graph->GetSchema());
	TestTrue(
		TEXT("backward fixture wire connects"),
		Schema->UEdGraphSchema::TryCreateConnection(Late->GetOutputPin(), Early->GetInputPin())
	);
	Obstacles.Add(
		FRerouteObstacle{
			Late, FBox2D{ FVector2D{ 900.0, 88.0 }, FVector2D{ 942.0, 112.0 } }
    }
	);
	Obstacles.Add(
		FRerouteObstacle{
			Early, FBox2D{ FVector2D{ -42.0, 88.0 }, FVector2D{ 0.0, 112.0 } }
    }
	);
	FRerouteEdge Edge;
	Edge.OutputPin = Late->GetOutputPin();
	Edge.InputPin = Early->GetInputPin();
	Edge.OutputAnchor = FVector2D{ 942.0, 100.0 };
	Edge.InputAnchor = FVector2D{ -42.0, 100.0 };
	Edge.StableKey = TEXT("Column.BackwardEdge");
	Edge.bExecution = false;
	Edge.RankSpan = 1;
	Edge.ColumnSpans = { ColumnA, ColumnB };
	return Edge;
}

/** Index of the first waypoint at (X, LaneY), or INDEX_NONE. */
static int32 FindKnot(const TArray<FVector2D>& Waypoints, const double X, const double LaneY)
{
	return Waypoints.IndexOfByPredicate(
		[X, LaneY](const FVector2D& Point)
		{ return FMath::IsNearlyEqual(Point.X, X) && FMath::IsNearlyEqual(Point.Y, LaneY); }
	);
}

void ExpectColumnKnots(const TArray<FVector2D>& Waypoints, const double LaneY)
{
	for (const double ExpectedX : { ColumnA.X, ColumnA.Y, ColumnB.X, ColumnB.Y })
	{
		TestTrue(
			*FString::Printf(TEXT("a reroute at column edge X %.0f on lane %.0f"), ExpectedX, LaneY),
			Waypoints.ContainsByPredicate(
				[ExpectedX, LaneY](const FVector2D& Point)
				{ return FMath::IsNearlyEqual(Point.X, ExpectedX) && FMath::IsNearlyEqual(Point.Y, LaneY); }
			)
		);
	}
}
END_DEFINE_SPEC(FK2ColumnRerouteSpec)

void FK2ColumnRerouteSpec::Define()
{
	BeforeEach(
		[this]()
		{
			const FString PackageName = FString::Printf(
				TEXT("/Temp/GraphFormatterColumnRoutes/P_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)
			);
			UPackage* Package = CreatePackage(*PackageName);
			Package->SetFlags(RF_Transient);
			UBlueprint* Blueprint = NewObject<UBlueprint>(Package, NAME_None, RF_Transient | RF_Transactional);
			Graph = NewObject<UEdGraph>(Blueprint, NAME_None, RF_Transient | RF_Transactional);
			Graph->Schema = UEdGraphSchema_K2::StaticClass();
			Source = AddKnot(FVector2D{ -42.0, 88.0 });
			Destination = AddKnot(FVector2D{ 900.0, 88.0 });
			ObstacleA = AddKnot(NodeInColumnA.Min);
			ObstacleB = AddKnot(NodeInColumnB.Min);
			const UEdGraphSchema_K2* Schema = Cast<UEdGraphSchema_K2>(Graph->GetSchema());
			TestTrue(
				TEXT("fixture wire connects"),
				Schema->UEdGraphSchema::TryCreateConnection(Source->GetOutputPin(), Destination->GetInputPin())
			);
			Settings = FRerouteSettings{};
			Settings.bColumnReroutes = true;
			Settings.MaxKnotsPerWire = 16;
			Obstacles = {
				FRerouteObstacle{ ObstacleA, NodeInColumnA },
				FRerouteObstacle{ ObstacleB, NodeInColumnB },
			};
		}
	);

	It(TEXT("Given a clear straight wire across two columns when planned then it gets a reroute at every column edge"),
	   [this]()
	   {
		   const FReroutePlan Plan = PlanEdge(MakeEdge(FVector2D{ 0.0, 100.0 }, FVector2D{ 900.0, 100.0 }));
		   if (!TestEqual(TEXT("one route"), Plan.Routes.Num(), 1)) { return; }
		   ExpectColumnKnots(Plan.Routes[0].Waypoints, 100.0);
		   TestEqual(TEXT("only the four column knots"), Plan.Routes[0].Waypoints.Num(), 4);
	   });

	It(TEXT("Given a preferred lane and offset pins when planned then drops sit beside the pins and column knots share the lane"),
	   [this]()
	   {
		   FRerouteEdge Edge = MakeEdge(FVector2D{ 0.0, 100.0 }, FVector2D{ 900.0, 420.0 });
		   Edge.bExecution = true;
		   Edge.PreferredLaneY = 100.0;
		   const FReroutePlan Plan = PlanEdge(Edge);
		   if (!TestEqual(TEXT("one route"), Plan.Routes.Num(), 1)) { return; }
		   const TArray<FVector2D>& Waypoints = Plan.Routes[0].Waypoints;
		   ExpectColumnKnots(Waypoints, 100.0);
		   if (!TestTrue(TEXT("has a final drop"), Waypoints.Num() >= 6)) { return; }
		   TestTrue(TEXT("first column knot is the first knot"), FMath::IsNearlyEqual(Waypoints[0].X, ColumnA.X));
		   TestTrue(
			   TEXT("the drop happens after the last column, beside the input"),
			   Waypoints.Last().X > ColumnB.Y && FMath::IsNearlyEqual(Waypoints.Last().Y, 420.0)
		   );
	   });

	It(TEXT("Given a node on the natural lane when planned then every column knot moves to one clear lane"),
	   [this]()
	   {
		   const FBox2D Blocker{
			   FVector2D{ 250.0, 60.0  },
               FVector2D{ 350.0, 140.0 }
		   };
		   Obstacles.Add(FRerouteObstacle{ AddKnot(Blocker.Min), Blocker });
		   const FReroutePlan Plan = PlanEdge(MakeEdge(FVector2D{ 0.0, 100.0 }, FVector2D{ 900.0, 100.0 }));
		   if (!TestEqual(TEXT("one route"), Plan.Routes.Num(), 1)) { return; }
		   const TArray<FVector2D>& Waypoints = Plan.Routes[0].Waypoints;
		   const FVector2D* FirstColumnKnot =
			   Waypoints.FindByPredicate([](const FVector2D& Point) { return FMath::IsNearlyEqual(Point.X, ColumnA.X); });
		   if (!TestNotNull(TEXT("a knot at column A's input edge"), FirstColumnKnot)) { return; }
		   TestFalse(TEXT("lane moved off the blocked row"), FMath::IsNearlyEqual(FirstColumnKnot->Y, 100.0));
		   ExpectColumnKnots(Waypoints, FirstColumnKnot->Y);
	   });

	It(TEXT("Given a knot cap below the column count when planned then the wire stays direct without a skip"),
	   [this]()
	   {
		   Settings.MaxKnotsPerWire = 3;
		   const FReroutePlan Plan = PlanEdge(MakeEdge(FVector2D{ 0.0, 100.0 }, FVector2D{ 900.0, 100.0 }));
		   TestEqual(TEXT("no route"), Plan.Routes.Num(), 0);
		   TestEqual(TEXT("not reported as a failed required route"), Plan.SkippedWires, 0);
	   });

	It(TEXT("Given the rule switched off when planned then a clear wire stays direct"),
	   [this]()
	   {
		   Settings.bColumnReroutes = false;
		   const FReroutePlan Plan = PlanEdge(MakeEdge(FVector2D{ 0.0, 100.0 }, FVector2D{ 900.0, 100.0 }));
		   TestEqual(TEXT("no route"), Plan.Routes.Num(), 0);
	   });

	It(TEXT("Given a backward wire across two columns when planned then it gets column-edge reroutes right to left on one lane"),
	   [this]()
	   {
		   const FReroutePlan Plan = PlanEdge(MakeBackwardEdge());
		   if (!TestEqual(TEXT("one route"), Plan.Routes.Num(), 1)) { return; }
		   const TArray<FVector2D>& Waypoints = Plan.Routes[0].Waypoints;
		   const FVector2D* FirstColumnKnot =
			   Waypoints.FindByPredicate([](const FVector2D& Point) { return FMath::IsNearlyEqual(Point.X, ColumnB.Y); });
		   if (!TestNotNull(TEXT("a knot at column B's output edge"), FirstColumnKnot)) { return; }
		   const double Lane = FirstColumnKnot->Y;
		   TestFalse(TEXT("the lane leaves the endpoints' row"), FMath::IsNearlyEqual(Lane, 100.0));
		   const int32 BOut = FindKnot(Waypoints, ColumnB.Y, Lane);
		   const int32 BIn = FindKnot(Waypoints, ColumnB.X, Lane);
		   const int32 AOut = FindKnot(Waypoints, ColumnA.Y, Lane);
		   const int32 AIn = FindKnot(Waypoints, ColumnA.X, Lane);
		   TestTrue(TEXT("every column edge has a knot on the lane"), BOut >= 0 && BIn >= 0 && AOut >= 0 && AIn >= 0);
		   TestTrue(TEXT("knots run right to left"), BOut < BIn && BIn < AOut && AOut < AIn);
		   TestTrue(TEXT("the first knot drops beside the output"), Waypoints[0].X > 942.0);
		   TestTrue(TEXT("the last knot rises beside the input"), Waypoints.Last().X < -42.0);
	   });

	It(TEXT("Given a clear gutter nearer than the outer channels when a backward wire is planned then it runs in the gutter"),
	   [this]()
	   {
		   // Far blockers push the generic channels to Y -680 and 880; Y 400 is clear of every
		   // obstacle's 48-unit clearance, the nearest being column A's node ending at 300.
		   for (const FBox2D& Blocker : {
					FBox2D{ FVector2D{ 300.0, -600.0 }, FVector2D{ 350.0, -500.0 } },
					FBox2D{ FVector2D{ 300.0, 700.0 },  FVector2D{ 350.0, 800.0 }  }
           })
		   {
			   Obstacles.Add(FRerouteObstacle{ AddKnot(Blocker.Min), Blocker });
		   }
		   FRerouteEdge Edge = MakeBackwardEdge();
		   Edge.GutterLanesY = { 400.0 };
		   const FReroutePlan Plan = PlanEdge(Edge);
		   if (!TestEqual(TEXT("one route"), Plan.Routes.Num(), 1)) { return; }
		   const TArray<FVector2D>& Waypoints = Plan.Routes[0].Waypoints;
		   TestTrue(TEXT("column B output knot in the gutter"), FindKnot(Waypoints, ColumnB.Y, 400.0) >= 0);
		   TestTrue(TEXT("column A input knot in the gutter"), FindKnot(Waypoints, ColumnA.X, 400.0) >= 0);
	   });

	It(TEXT("Given a knot cap below the column count when a backward wire is planned then it keeps the plain backward route"),
	   [this]()
	   {
		   Settings.MaxKnotsPerWire = 4;
		   const FReroutePlan Plan = PlanEdge(MakeBackwardEdge());
		   if (!TestEqual(TEXT("one route"), Plan.Routes.Num(), 1)) { return; }
		   TestEqual(TEXT("four corner knots"), Plan.Routes[0].Waypoints.Num(), 4);
	   });

	It(TEXT("Given the rule switched off when a backward wire is planned then it gets no column knots"),
	   [this]()
	   {
		   Settings.bColumnReroutes = false;
		   const FReroutePlan Plan = PlanEdge(MakeBackwardEdge());
		   if (!TestEqual(TEXT("one route"), Plan.Routes.Num(), 1)) { return; }
		   TestEqual(TEXT("four corner knots"), Plan.Routes[0].Waypoints.Num(), 4);
	   });

	It(TEXT("Given a planned column route when applied then real knots exist at each column edge"),
	   [this]()
	   {
		   const FReroutePlan Plan = PlanEdge(MakeEdge(FVector2D{ 0.0, 100.0 }, FVector2D{ 900.0, 100.0 }));
		   const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Graph, Plan);
		   TestEqual(TEXT("four knots created"), Result.CreatedKnots, 4);
		   TestFalse(TEXT("topology intact"), Result.HasFatalError());
		   TestFalse(TEXT("direct link replaced"), Source->GetOutputPin()->LinkedTo.Contains(Destination->GetInputPin()));
	   });
}
} // namespace GraphFormatter::K2::ColumnRerouteTests

#endif
