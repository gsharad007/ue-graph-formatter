/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2RerouteRouter.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GraphEditorSettings.h"
#include "K2/K2RerouteCleanup.h"
#include "K2Node_DeadClass.h"
#include "K2Node_GetClassDefaults.h"
#include "K2Node_Knot.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "ScopedTransaction.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Tests/UndoTestUtils.h"

namespace GraphFormatter::K2::Tests
{
namespace
{
constexpr TCHAR GeneratedRerouteMetadataKey[] = TEXT("GraphFormatter.GeneratedReroute");
constexpr TCHAR LogicalEdgeMetadataKey[] = TEXT("GraphFormatter.LogicalEdge");
constexpr TCHAR RouteOrdinalMetadataKey[] = TEXT("GraphFormatter.RouteOrdinal");

struct FRouteFixture
{
	UEdGraph* Graph = nullptr;
	UK2Node_Knot* Source = nullptr;
	UK2Node_Knot* Destination = nullptr;
};

UEdGraph* MakeGraph()
{
	const FString PackageName =
		FString::Printf(TEXT("/Temp/GraphFormatterRoutingTests/P_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	UPackage* Package = CreatePackage(*PackageName);
	Package->SetFlags(RF_Transient);
	UBlueprint* Blueprint = NewObject<UBlueprint>(Package, NAME_None, RF_Transient | RF_Transactional);
	UEdGraph* Graph = NewObject<UEdGraph>(Blueprint, NAME_None, RF_Transient | RF_Transactional);
	Graph->Schema = UEdGraphSchema_K2::StaticClass();
	return Graph;
}

UK2Node_Knot* AddKnot(UEdGraph& Graph, const FVector2D Position)
{
	FGraphNodeCreator<UK2Node_Knot> NodeCreator(Graph);
	UK2Node_Knot* Knot = NodeCreator.CreateNode(false);
	Knot->NodePosX = FMath::RoundToInt(Position.X);
	Knot->NodePosY = FMath::RoundToInt(Position.Y);
	NodeCreator.Finalize();
	return Knot;
}

UK2Node_DeadClass* AddPlainK2Node(UEdGraph& Graph, const FVector2D Position)
{
	FGraphNodeCreator<UK2Node_DeadClass> NodeCreator(Graph);
	UK2Node_DeadClass* Node = NodeCreator.CreateNode(false);
	Node->NodePosX = FMath::RoundToInt(Position.X);
	Node->NodePosY = FMath::RoundToInt(Position.Y);
	NodeCreator.Finalize();
	return Node;
}

bool Connect(const UEdGraph& Graph, UK2Node_Knot& Source, UK2Node_Knot& Destination)
{
	const UEdGraphSchema_K2* Schema = Cast<UEdGraphSchema_K2>(Graph.GetSchema());
	return Schema && Schema->UEdGraphSchema::TryCreateConnection(Source.GetOutputPin(), Destination.GetInputPin());
}

bool HasDirectLink(const UK2Node_Knot& Source, const UK2Node_Knot& Destination)
{ return Source.GetOutputPin()->LinkedTo.Contains(Destination.GetInputPin()); }

bool IsGenerated(const UEdGraphNode* Node) { return FK2RerouteRouter::IsGeneratedRerouteNode(Node); }

TArray<UK2Node_Knot*> GetGeneratedKnots(const UEdGraph& Graph)
{
	TArray<UK2Node_Knot*> Result;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node.Get());
		if (Knot && IsGenerated(Knot)) { Result.Add(Knot); }
	}

	Result.Sort(
		[](const UK2Node_Knot& Left, const UK2Node_Knot& Right)
		{
			FMetaData& LeftMetaData = Left.GetOutermost()->GetMetaData();
			FMetaData& RightMetaData = Right.GetOutermost()->GetMetaData();
			const int32 LeftOrdinal = FCString::Atoi(*LeftMetaData.GetValue(&Left, RouteOrdinalMetadataKey));
			const int32 RightOrdinal = FCString::Atoi(*RightMetaData.GetValue(&Right, RouteOrdinalMetadataKey));
			return LeftOrdinal < RightOrdinal;
		}
	);
	return Result;
}

TArray<UK2Node_Knot*> GetGeneratedKnotsForLogicalEdge(const UEdGraph& Graph, const FString& StableKey)
{
	TArray<UK2Node_Knot*> Result;
	for (UK2Node_Knot* Knot : GetGeneratedKnots(Graph))
	{
		FMetaData& MetaData = Knot->GetOutermost()->GetMetaData();
		if (MetaData.GetValue(Knot, LogicalEdgeMetadataKey) == StableKey) { Result.Add(Knot); }
	}
	return Result;
}

FVector2D GetKnotCenter(const UK2Node_Knot& Knot) { return FVector2D(Knot.NodePosX + 21.0, Knot.NodePosY + 12.0); }

double SignedArea(const FVector2D A, const FVector2D B, const FVector2D C)
{ return (B.X - A.X) * (C.Y - A.Y) - (B.Y - A.Y) * (C.X - A.X); }

bool SegmentsCrossProperlyForMultiplicityTest(const FVector2D A, const FVector2D B, const FVector2D C, const FVector2D D)
{
	const double First = SignedArea(A, B, C);
	const double Second = SignedArea(A, B, D);
	const double Third = SignedArea(C, D, A);
	const double Fourth = SignedArea(C, D, B);
	return ((First > UE_DOUBLE_SMALL_NUMBER && Second < -UE_DOUBLE_SMALL_NUMBER)
			|| (First < -UE_DOUBLE_SMALL_NUMBER && Second > UE_DOUBLE_SMALL_NUMBER))
		&& ((Third > UE_DOUBLE_SMALL_NUMBER && Fourth < -UE_DOUBLE_SMALL_NUMBER)
			|| (Third < -UE_DOUBLE_SMALL_NUMBER && Fourth > UE_DOUBLE_SMALL_NUMBER));
}

int32 CountProperPolylineCrossings(TConstArrayView<FVector2D> Polyline, const FVector2D BarrierStart, const FVector2D BarrierEnd)
{
	int32 Result = 0;
	for (int32 Index = 1; Index < Polyline.Num(); ++Index)
	{
		if (SegmentsCrossProperlyForMultiplicityTest(Polyline[Index - 1], Polyline[Index], BarrierStart, BarrierEnd))
		{
			++Result;
		}
	}
	return Result;
}

int32 CountGeneratedKnotsOnPath(const UK2Node_Knot& Source, const UK2Node_Knot& Destination, TArray<UK2Node_Knot*>* OutPath = nullptr)
{
	UEdGraphPin* CurrentOutput = Source.GetOutputPin();
	TSet<const UEdGraphNode*> Visited;
	int32 KnotCount = 0;

	while (CurrentOutput)
	{
		if (CurrentOutput->LinkedTo.Num() != 1) { return INDEX_NONE; }

		UEdGraphPin* NextInput = CurrentOutput->LinkedTo[0];
		if (NextInput == Destination.GetInputPin()) { return KnotCount; }

		UK2Node_Knot* NextKnot = NextInput ? Cast<UK2Node_Knot>(NextInput->GetOwningNodeUnchecked()) : nullptr;
		if (!NextKnot || NextInput != NextKnot->GetInputPin() || !IsGenerated(NextKnot) || Visited.Contains(NextKnot))
		{
			return INDEX_NONE;
		}

		Visited.Add(NextKnot);
		if (OutPath) { OutPath->Add(NextKnot); }
		++KnotCount;
		CurrentOutput = NextKnot->GetOutputPin();
	}

	return INDEX_NONE;
}

FRouteFixture MakeBackwardFixture()
{
	FRouteFixture Fixture;
	Fixture.Graph = MakeGraph();
	Fixture.Source = AddKnot(*Fixture.Graph, FVector2D(400.0, 100.0));
	Fixture.Destination = AddKnot(*Fixture.Graph, FVector2D(100.0, 100.0));
	Connect(*Fixture.Graph, *Fixture.Source, *Fixture.Destination);
	return Fixture;
}

FRerouteEdge MakeEdge(
	FRouteFixture& Fixture,
	const FString& StableKey,
	const FVector2D OutputAnchor = FVector2D(400.0, 100.0),
	const FVector2D InputAnchor = FVector2D(100.0, 100.0)
)
{
	FRerouteEdge Edge;
	Edge.OutputPin = Fixture.Source->GetOutputPin();
	Edge.InputPin = Fixture.Destination->GetInputPin();
	Edge.OutputAnchor = OutputAnchor;
	Edge.InputAnchor = InputAnchor;
	Edge.StableKey = StableKey;
	Edge.bExecution = true;
	return Edge;
}

FRerouteResult RouteEdge(
	FRouteFixture& Fixture,
	const FRerouteEdge& Edge,
	TConstArrayView<FRerouteObstacle> Obstacles = {},
	const FRerouteSettings& Settings = FRerouteSettings()
)
{
	TSet<UEdGraphNode*> Scope;
	Scope.Add(Fixture.Source);
	Scope.Add(Fixture.Destination);
	return FK2RerouteRouter::Route(*Fixture.Graph, MakeArrayView(&Edge, 1), Obstacles, Scope, Settings, 16.0);
}

TArray<FRerouteEdge> MakePathSegmentEdges(const UK2Node_Knot& Source, const UK2Node_Knot& Destination, const FString& StableKey)
{
	TArray<FRerouteEdge> Edges;
	UEdGraphPin* CurrentOutput = Source.GetOutputPin();
	int32 SegmentIndex = 0;
	while (CurrentOutput && CurrentOutput->LinkedTo.Num() == 1)
	{
		UEdGraphPin* NextInput = CurrentOutput->LinkedTo[0];
		FRerouteEdge& Segment = Edges.AddDefaulted_GetRef();
		Segment.OutputPin = CurrentOutput;
		Segment.InputPin = NextInput;
		Segment.OutputAnchor = FVector2D(400.0 - SegmentIndex * 32.0, 100.0);
		Segment.InputAnchor = FVector2D(368.0 - SegmentIndex * 32.0, 100.0);
		Segment.StableKey = FString::Printf(TEXT("%s.Segment.%d"), *StableKey, SegmentIndex);
		Segment.bExecution = true;
		++SegmentIndex;

		if (NextInput == Destination.GetInputPin()) { break; }

		UK2Node_Knot* NextKnot = NextInput ? Cast<UK2Node_Knot>(NextInput->GetOwningNodeUnchecked()) : nullptr;
		CurrentOutput = NextKnot ? NextKnot->GetOutputPin() : nullptr;
	}
	return Edges;
}

enum class EEdgeOrder : uint8
{
	Canonical,
	Reversed
};

enum class ESecondWireKind : uint8
{
	Data,
	Execution
};

struct FCompetingRouteFixture
{
	UEdGraph* Graph = nullptr;
	TArray<FRerouteEdge> Edges;
	TSet<UEdGraphNode*> Scope;
};

FCompetingRouteFixture MakeCompetingRouteFixture(const EEdgeOrder EdgeOrder)
{
	FCompetingRouteFixture Fixture;
	Fixture.Graph = MakeGraph();
	UK2Node_Knot* FirstSource = AddKnot(*Fixture.Graph, FVector2D(400.0, 100.0));
	UK2Node_Knot* FirstDestination = AddKnot(*Fixture.Graph, FVector2D(100.0, 100.0));
	UK2Node_Knot* SecondSource = AddKnot(*Fixture.Graph, FVector2D(400.0, 100.0));
	UK2Node_Knot* SecondDestination = AddKnot(*Fixture.Graph, FVector2D(100.0, 100.0));
	Connect(*Fixture.Graph, *FirstSource, *FirstDestination);
	Connect(*Fixture.Graph, *SecondSource, *SecondDestination);

	FRerouteEdge FirstEdge;
	FirstEdge.OutputPin = FirstSource->GetOutputPin();
	FirstEdge.InputPin = FirstDestination->GetInputPin();
	FirstEdge.OutputAnchor = FVector2D(400.0, 100.0);
	FirstEdge.InputAnchor = FVector2D(100.0, 100.0);
	FirstEdge.StableKey = TEXT("Competing.A");
	FirstEdge.bExecution = true;
	FRerouteEdge SecondEdge;
	SecondEdge.OutputPin = SecondSource->GetOutputPin();
	SecondEdge.InputPin = SecondDestination->GetInputPin();
	SecondEdge.OutputAnchor = FVector2D(400.0, 100.0);
	SecondEdge.InputAnchor = FVector2D(100.0, 100.0);
	SecondEdge.StableKey = TEXT("Competing.B");
	SecondEdge.bExecution = true;
	if (EdgeOrder == EEdgeOrder::Reversed) { Fixture.Edges = { SecondEdge, FirstEdge }; }
	else
	{
		Fixture.Edges = { FirstEdge, SecondEdge };
	}

	Fixture.Scope = { FirstSource, FirstDestination, SecondSource, SecondDestination };
	return Fixture;
}

struct FCrossingRouteFixture
{
	UEdGraph* Graph = nullptr;
	UK2Node_Knot* FirstSource = nullptr;
	UK2Node_Knot* FirstDestination = nullptr;
	UK2Node_Knot* SecondSource = nullptr;
	UK2Node_Knot* SecondDestination = nullptr;
	TArray<FRerouteEdge> Edges;
	TSet<UEdGraphNode*> Scope;
};

FCrossingRouteFixture MakeCrossingRouteFixture(
	const ESecondWireKind SecondWireKind, const EEdgeOrder EdgeOrder = EEdgeOrder::Canonical
)
{
	FCrossingRouteFixture Fixture;
	Fixture.Graph = MakeGraph();
	Fixture.FirstSource = AddKnot(*Fixture.Graph, FVector2D(0.0, 0.0));
	Fixture.FirstDestination = AddKnot(*Fixture.Graph, FVector2D(400.0, 200.0));
	Fixture.SecondSource = AddKnot(*Fixture.Graph, FVector2D(0.0, 200.0));
	Fixture.SecondDestination = AddKnot(*Fixture.Graph, FVector2D(400.0, 0.0));
	Connect(*Fixture.Graph, *Fixture.FirstSource, *Fixture.FirstDestination);
	Connect(*Fixture.Graph, *Fixture.SecondSource, *Fixture.SecondDestination);

	FRerouteEdge FirstEdge;
	FirstEdge.OutputPin = Fixture.FirstSource->GetOutputPin();
	FirstEdge.InputPin = Fixture.FirstDestination->GetInputPin();
	FirstEdge.OutputAnchor = FVector2D(0.0, 0.0);
	FirstEdge.InputAnchor = FVector2D(400.0, 200.0);
	FirstEdge.StableKey = TEXT("Crossing.Execution");
	FirstEdge.bExecution = true;

	FRerouteEdge SecondEdge;
	SecondEdge.OutputPin = Fixture.SecondSource->GetOutputPin();
	SecondEdge.InputPin = Fixture.SecondDestination->GetInputPin();
	SecondEdge.OutputAnchor = FVector2D(0.0, 200.0);
	SecondEdge.InputAnchor = FVector2D(400.0, 0.0);
	SecondEdge.StableKey = SecondWireKind == ESecondWireKind::Execution ? TEXT("Crossing.OtherExecution")
																		: TEXT("Crossing.Data");
	SecondEdge.bExecution = SecondWireKind == ESecondWireKind::Execution;
	if (EdgeOrder == EEdgeOrder::Reversed) { Fixture.Edges = { SecondEdge, FirstEdge }; }
	else
	{
		Fixture.Edges = { FirstEdge, SecondEdge };
	}

	Fixture.Scope = { Fixture.FirstSource, Fixture.FirstDestination, Fixture.SecondSource, Fixture.SecondDestination };
	return Fixture;
}

struct FDenseRouteFixture
{
	UEdGraph* Graph = nullptr;
	TArray<UK2Node_Knot*> Sources;
	TArray<UK2Node_Knot*> Destinations;
	TArray<FRerouteEdge> Edges;
	TSet<UEdGraphNode*> Scope;
};

FDenseRouteFixture MakeDenseRouteFixture(const EEdgeOrder EdgeOrder)
{
	FDenseRouteFixture Fixture;
	Fixture.Graph = MakeGraph();
	constexpr int32 EdgeCount = 12;
	for (int32 Index = 0; Index < EdgeCount; ++Index)
	{
		const double Y = Index * 96.0;
		UK2Node_Knot* Source = AddKnot(*Fixture.Graph, FVector2D(0.0, Y));
		UK2Node_Knot* Destination = AddKnot(*Fixture.Graph, FVector2D(400.0, Y));
		Connect(*Fixture.Graph, *Source, *Destination);
		Fixture.Sources.Add(Source);
		Fixture.Destinations.Add(Destination);
		Fixture.Scope.Add(Source);
		Fixture.Scope.Add(Destination);

		FRerouteEdge Edge;
		Edge.OutputPin = Source->GetOutputPin();
		Edge.InputPin = Destination->GetInputPin();
		Edge.OutputAnchor = FVector2D(400.0, Y);
		Edge.InputAnchor = FVector2D(0.0, Y);
		Edge.StableKey = FString::Printf(TEXT("Dense.%02d"), Index);
		Edge.bExecution = true;
		if (EdgeOrder == EEdgeOrder::Reversed) { Fixture.Edges.Insert(MoveTemp(Edge), 0); }
		else
		{
			Fixture.Edges.Add(MoveTemp(Edge));
		}
	}
	return Fixture;
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteBackwardObstacleTopologyTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.BackwardObstaclePreservesOtherLinks",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteBackwardObstacleTopologyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	TestNotNull(TEXT("transient K2 graph was created"), Fixture.Graph);
	TestNotNull(TEXT("source knot was created"), Fixture.Source);
	TestNotNull(TEXT("destination knot was created"), Fixture.Destination);
	TestTrue(TEXT("fixture starts with its direct link"), HasDirectLink(*Fixture.Source, *Fixture.Destination));

	UK2Node_Knot* OtherSource = AddKnot(*Fixture.Graph, FVector2D(0.0, 400.0));
	UK2Node_Knot* OtherDestination = AddKnot(*Fixture.Graph, FVector2D(300.0, 400.0));
	TestTrue(TEXT("unrelated link was created"), Connect(*Fixture.Graph, *OtherSource, *OtherDestination));
	UK2Node_Knot* ObstacleNode = AddKnot(*Fixture.Graph, FVector2D(250.0, 100.0));

	FRerouteObstacle Obstacle;
	Obstacle.Node = ObstacleNode;
	Obstacle.Bounds = FBox2D(FVector2D(200.0, 50.0), FVector2D(300.0, 150.0));
	const FRerouteEdge Edge = MakeEdge(Fixture, TEXT("Backward.Obstructed"));
	const FRerouteResult Result = RouteEdge(Fixture, Edge, MakeArrayView(&Obstacle, 1));

	TestEqual(TEXT("one logical wire was routed"), Result.RoutedWires, 1);
	TestTrue(TEXT("the route contains knots"), Result.CreatedKnots > 0);
	TestEqual(TEXT("successful route has no skipped wires"), Result.SkippedWires, 0);
	TestFalse(TEXT("the original direct edge was removed"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestTrue(TEXT("the unrelated edge remains direct"), HasDirectLink(*OtherSource, *OtherDestination));
	TestEqual(
		TEXT("the replacement chain reaches the original destination"),
		CountGeneratedKnotsOnPath(*Fixture.Source, *Fixture.Destination),
		Result.CreatedKnots
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ReroutePlanApplySeparationTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.PlanIsNonMutatingUntilApplied",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ReroutePlanApplySeparationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	const FRerouteEdge Edge = MakeEdge(Fixture, TEXT("PlanApply.LogicalEdge"));
	const TSet<UEdGraphNode*> Scope = { Fixture.Source, Fixture.Destination };
	const int32 OriginalNodeCount = Fixture.Graph->Nodes.Num();
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);

	const FReroutePlan Plan = FK2RerouteRouter::Plan(
		MakeArrayView(&Edge, 1), TConstArrayView<FRerouteObstacle>(), Scope, FRerouteSettings(), 16.0
	);
	TestEqual(TEXT("one required route is planned"), Plan.Routes.Num(), 1);
	TestEqual(TEXT("planning does not add graph nodes"), Fixture.Graph->Nodes.Num(), OriginalNodeCount);
	TestTrue(TEXT("planning preserves the original direct link"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestFalse(TEXT("planning leaves the package clean"), Fixture.Graph->GetOutermost()->IsDirty());

	const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Fixture.Graph, Plan);
	TestEqual(TEXT("applying the plan routes one wire"), Result.RoutedWires, 1);
	TestTrue(TEXT("applying the plan creates reroute nodes"), Result.CreatedKnots > 0);
	TestFalse(TEXT("applying the plan removes the direct link"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteTransactionRollbackTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.AppliedRouteRollsBackWithItsTransaction",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteTransactionRollbackTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	if (GEditor == nullptr || GEditor->Trans == nullptr || GEditor->IsTransactionActive())
	{
		AddError(TEXT("An idle editor transaction buffer is required."));
		return false;
	}
	UPackage* Package = CreatePackage(
		*FString::Printf(TEXT("/Temp/GraphFormatterRoutingTests/R_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits))
	);
	Package->SetFlags(RF_Transient);
	const TStrongObjectPtr<UBlueprint> Blueprint(
		FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			Package,
			TEXT("BP_RouteRollback"),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass()
		)
	);
	FRouteFixture Fixture;
	Fixture.Graph = Blueprint->UbergraphPages[0];
	Fixture.Source = AddKnot(*Fixture.Graph, FVector2D(400.0, 100.0));
	Fixture.Destination = AddKnot(*Fixture.Graph, FVector2D(100.0, 100.0));
	Connect(*Fixture.Graph, *Fixture.Source, *Fixture.Destination);
	const FRerouteEdge Edge = MakeEdge(Fixture, TEXT("Rollback.LogicalEdge"));
	const TSet<UEdGraphNode*> Scope = { Fixture.Source, Fixture.Destination };
	const int32 OriginalNodeCount = Fixture.Graph->Nodes.Num();
	const int32 QueueBefore = UndoQueueLength();
	const TOptional<FGuid> NewestBefore = NewestUndoableTransactionId();
	const FReroutePlan Plan = FK2RerouteRouter::Plan(
		MakeArrayView(&Edge, 1), TConstArrayView<FRerouteObstacle>(), Scope, FRerouteSettings(), 16.0
	);
	{
		const FScopedTransaction Transaction(FText::FromString(TEXT("GraphFormatter rollback test")));
		Fixture.Graph->Modify(false);
		const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Fixture.Graph, Plan);
		TestEqual(TEXT("precondition: one wire is routed"), Result.RoutedWires, 1);
		TestTrue(TEXT("precondition: reroute nodes are created"), Result.CreatedKnots > 0);
		TestFalse(TEXT("precondition: the direct link is replaced"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	}

	const TOptional<FGuid> PlanId = TransactionAddedSince(NewestBefore);
	if (!TestTrue(TEXT("the newest Undo entry is the test's"), PlanId.IsSet())) { return false; }
	TestEqual(TEXT("the transaction applies in reverse"), UndoIfNewest(PlanId), EUndoResult::Undone);
	TestEqual(TEXT("no Undo entry remains"), UndoQueueLength(), QueueBefore);
	TestEqual(TEXT("every created reroute node is gone"), Fixture.Graph->Nodes.Num(), OriginalNodeCount);
	TestTrue(TEXT("the direct link is back"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestEqual(TEXT("the source has exactly its original link"), Fixture.Source->GetOutputPin()->LinkedTo.Num(), 1);
	TestEqual(TEXT("the destination has exactly its original link"), Fixture.Destination->GetInputPin()->LinkedTo.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteReconstructedPlannedPinsTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.PlannedPinReconstructionResolvesLiveEndpoints",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteReconstructedPlannedPinsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	const FRerouteEdge Edge = MakeEdge(Fixture, TEXT("PlanApply.ReconstructedPins"));
	const TSet<UEdGraphNode*> Scope = { Fixture.Source, Fixture.Destination };
	const FReroutePlan Plan = FK2RerouteRouter::Plan(
		MakeArrayView(&Edge, 1), TConstArrayView<FRerouteObstacle>(), Scope, FRerouteSettings(), 16.0
	);
	TestEqual(TEXT("one route is planned before endpoint reconstruction"), Plan.Routes.Num(), 1);

	UEdGraphPin* OldOutputPin = Fixture.Source->GetOutputPin();
	UEdGraphPin* OldInputPin = Fixture.Destination->GetInputPin();
	const FGuid OutputPinId = OldOutputPin->PinId;
	const FGuid InputPinId = OldInputPin->PinId;
	Fixture.Source->ReconstructNode();
	Fixture.Destination->ReconstructNode();
	// WORKAROUND: UK2Node::TryRewireOldPinsToNewPinsFast skips DestroyPinList; trash old pins like a rebuild.
	for (UEdGraphPin* OldPin : { OldOutputPin, OldInputPin })
	{
		if (OldPin->WasTrashed()) { continue; }
		TestEqual(TEXT("an old pin the fast rebuild kept has no links left"), OldPin->LinkedTo.Num(), 0);
		OldPin->BreakAllPinLinks();
		UEdGraphNode::DestroyPin(OldPin);
	}
	TestTrue(TEXT("source reconstruction trashes the raw planned output pin"), OldOutputPin->WasTrashed());
	TestTrue(TEXT("destination reconstruction trashes the raw planned input pin"), OldInputPin->WasTrashed());
	TestEqual(TEXT("source reconstruction preserves the stable pin ID"), Fixture.Source->GetOutputPin()->PinId, OutputPinId);
	TestEqual(
		TEXT("destination reconstruction preserves the stable pin ID"), Fixture.Destination->GetInputPin()->PinId, InputPinId
	);
	TestTrue(
		TEXT("endpoint reconstruction preserves the direct logical edge"),
		HasDirectLink(*Fixture.Source, *Fixture.Destination)
	);

	const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Fixture.Graph, Plan);
	TestEqual(TEXT("the stale-pointer plan still routes one wire"), Result.RoutedWires, 1);
	TestFalse(TEXT("stable endpoint resolution avoids a fatal topology error"), Result.HasFatalError());
	TestTrue(TEXT("the applied route creates its generated knot chain"), Result.CreatedKnots > 0);
	TestEqual(
		TEXT("the generated chain reaches the reconstructed destination"),
		CountGeneratedKnotsOnPath(*Fixture.Source, *Fixture.Destination),
		Result.CreatedKnots
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSourceFanOutTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.SourceFanOutPreservesUnrelatedBranch",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSourceFanOutTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UEdGraph* Graph = MakeGraph();
	UK2Node_DeadClass* Source = AddPlainK2Node(*Graph, FVector2D(400.0, 100.0));
	UK2Node_Knot* Destination = AddKnot(*Graph, FVector2D(100.0, 100.0));
	UK2Node_Knot* OtherDestination = AddKnot(*Graph, FVector2D(100.0, 260.0));
	UEdGraphPin* SourceOutput = Source->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Wildcard, TEXT("Value"));
	const UEdGraphSchema_K2* Schema = Cast<UEdGraphSchema_K2>(Graph->GetSchema());
	TestNotNull(TEXT("the K2 schema is available"), Schema);
	TestTrue(
		TEXT("the source output connects to the branch selected for routing"),
		Schema != nullptr && Schema->UEdGraphSchema::TryCreateConnection(SourceOutput, Destination->GetInputPin())
	);
	TestTrue(
		TEXT("the source output accepts an unrelated fan-out branch"),
		Schema != nullptr && Schema->UEdGraphSchema::TryCreateConnection(SourceOutput, OtherDestination->GetInputPin())
	);
	const FString StableKey = TEXT("FanOut.LogicalEdge");
	FRerouteEdge Edge;
	Edge.OutputPin = SourceOutput;
	Edge.InputPin = Destination->GetInputPin();
	Edge.OutputAnchor = FVector2D(400.0, 100.0);
	Edge.InputAnchor = FVector2D(100.0, 100.0);
	Edge.StableKey = StableKey;
	Edge.bExecution = true;
	const TSet<UEdGraphNode*> Scope = { Source, Destination, OtherDestination };
	const FRerouteResult Result = FK2RerouteRouter::Route(
		*Graph, MakeArrayView(&Edge, 1), TConstArrayView<FRerouteObstacle>(), Scope, FRerouteSettings(), 16.0
	);
	const TArray<UK2Node_Knot*> Generated = GetGeneratedKnotsForLogicalEdge(*Graph, StableKey);
	if (!Result.Diagnostics.IsEmpty())
	{
		AddInfo(TEXT("Fan-out route diagnostics: ") + FString::Join(Result.Diagnostics, TEXT(" | ")));
	}

	TestEqual(TEXT("one fan-out branch is routed"), Result.RoutedWires, 1);
	TestTrue(
		TEXT("the unrelated source branch remains direct"), SourceOutput->LinkedTo.Contains(OtherDestination->GetInputPin())
	);
	TestFalse(TEXT("the replaced branch is no longer direct"), SourceOutput->LinkedTo.Contains(Destination->GetInputPin()));
	if (!Generated.IsEmpty())
	{
		TestTrue(
			TEXT("the generated chain begins at the shared source output"),
			Generated[0]->GetInputPin()->LinkedTo.Contains(SourceOutput)
		);
		TestTrue(
			TEXT("the generated chain ends at the intended destination input"),
			Generated.Last()->GetOutputPin()->LinkedTo.Contains(Destination->GetInputPin())
		);
	}
	else
	{
		AddError(TEXT("the routed fan-out branch created no generated knots"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteRepeatedPassDoesNotGrowTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.RepeatedPassDoesNotGrowGeneratedChain",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteRepeatedPassDoesNotGrowTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	const FString StableKey = TEXT("Repeated.LogicalEdge");
	const FRerouteEdge OriginalEdge = MakeEdge(Fixture, StableKey);
	const FRerouteResult FirstResult = RouteEdge(Fixture, OriginalEdge);
	TestTrue(TEXT("first pass creates a route"), FirstResult.WasModified());

	TArray<FRerouteEdge> SegmentEdges = MakePathSegmentEdges(*Fixture.Source, *Fixture.Destination, StableKey);
	TSet<UEdGraphNode*> Scope;
	for (const TObjectPtr<UEdGraphNode>& Node : Fixture.Graph->Nodes)
	{
		if (Node) { Scope.Add(Node.Get()); }
	}

	const int32 NodeCountBefore = Fixture.Graph->Nodes.Num();
	const int32 GeneratedCountBefore = GetGeneratedKnots(*Fixture.Graph).Num();
	const FRerouteSettings Settings;
	const FRerouteResult SecondResult =
		FK2RerouteRouter::Route(*Fixture.Graph, SegmentEdges, TConstArrayView<FRerouteObstacle>(), Scope, Settings, 16.0);

	TestFalse(TEXT("a repeated pass creates no knots"), SecondResult.WasModified());
	TestEqual(TEXT("a repeated pass does not grow the graph"), Fixture.Graph->Nodes.Num(), NodeCountBefore);
	TestEqual(TEXT("the generated chain length is stable"), GetGeneratedKnots(*Fixture.Graph).Num(), GeneratedCountBefore);
	TestEqual(
		TEXT("the original chain remains connected"),
		CountGeneratedKnotsOnPath(*Fixture.Source, *Fixture.Destination),
		GeneratedCountBefore
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteMaximumKnotLimitTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.MaximumKnotLimitPreservesOriginalLink",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteMaximumKnotLimitTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	const FRerouteEdge Edge = MakeEdge(Fixture, TEXT("KnotLimit.LogicalEdge"));
	FRerouteSettings Settings;
	Settings.MaxKnotsPerWire = 1;
	const int32 NodeCountBefore = Fixture.Graph->Nodes.Num();
	const FRerouteResult Result = RouteEdge(Fixture, Edge, {}, Settings);

	TestFalse(TEXT("over-budget route makes no mutation"), Result.WasModified());
	TestEqual(TEXT("over-budget required route is reported as skipped"), Result.SkippedWires, 1);
	TestEqual(TEXT("over-budget required route emits one diagnostic"), Result.Diagnostics.Num(), 1);
	if (Result.Diagnostics.Num() == 1)
	{
		TestTrue(
			TEXT("over-budget diagnostic identifies the logical edge"),
			Result.Diagnostics[0].Contains(TEXT("KnotLimit.LogicalEdge"))
		);
		TestTrue(
			TEXT("over-budget diagnostic explains the configured limit"),
			Result.Diagnostics[0].Contains(TEXT("configured limit"))
		);
	}
	TestEqual(TEXT("over-budget route spawns no transient knots"), Fixture.Graph->Nodes.Num(), NodeCountBefore);
	TestTrue(TEXT("over-budget route preserves the original link"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestEqual(TEXT("over-budget route leaves source topology unchanged"), Fixture.Source->GetOutputPin()->LinkedTo.Num(), 1);
	TestEqual(
		TEXT("over-budget route leaves destination topology unchanged"), Fixture.Destination->GetInputPin()->LinkedTo.Num(), 1
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteUnneededRouteTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.UnneededForwardRouteIsNoOp",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteUnneededRouteTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	const FRerouteEdge Edge =
		MakeEdge(Fixture, TEXT("Forward.Clear.LogicalEdge"), FVector2D(0.0, 100.0), FVector2D(400.0, 100.0));
	const int32 NodeCountBefore = Fixture.Graph->Nodes.Num();
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);
	const FRerouteResult Result = RouteEdge(Fixture, Edge);

	TestFalse(TEXT("clear forward route makes no mutation"), Result.WasModified());
	TestFalse(TEXT("clear forward no-op leaves its package clean"), Fixture.Graph->GetOutermost()->IsDirty());
	TestEqual(TEXT("clear forward route does not grow the graph"), Fixture.Graph->Nodes.Num(), NodeCountBefore);
	TestTrue(TEXT("clear forward route remains direct"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteDisabledDataRoutingTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.DisabledDataRoutingNeverMutatesDataWire",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteDisabledDataRoutingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	FRerouteEdge Edge = MakeEdge(Fixture, TEXT("Data.Disabled.LogicalEdge"));
	Edge.bExecution = false;
	FRerouteSettings Settings;
	Settings.bRouteDataWires = false;
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);
	const FRerouteResult Result = RouteEdge(Fixture, Edge, {}, Settings);

	TestFalse(TEXT("disabled data routing creates no knots"), Result.WasModified());
	TestTrue(TEXT("the backward data wire remains direct"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestFalse(TEXT("the disabled data no-op leaves the package clean"), Fixture.Graph->GetOutermost()->IsDirty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteNarrowForwardObstacleTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.NarrowForwardGapFindsNonSelfIntersectingChannel",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteNarrowForwardObstacleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	UK2Node_Knot* MiddleObstacle = AddKnot(*Fixture.Graph, FVector2D(20.0, 90.0));
	FRerouteEdge Edge =
		MakeEdge(Fixture, TEXT("Forward.Narrow.LogicalEdge"), FVector2D(0.0, 100.0), FVector2D(128.0, 100.0));
	TArray<FRerouteObstacle> Obstacles = {
		FRerouteObstacle{ Fixture.Source,      FBox2D(FVector2D(-100.0, 60.0), FVector2D(0.0,   140.0)) },
		FRerouteObstacle{ Fixture.Destination, FBox2D(FVector2D(128.0,  60.0), FVector2D(228.0, 140.0)) },
		FRerouteObstacle{ MiddleObstacle,      FBox2D(FVector2D(60.0,   88.0), FVector2D(68.0,  112.0)) },
	};
	FRerouteSettings Settings;
	Settings.ObstacleClearance = 8.0;
	Settings.ChannelSpacing = 32.0;
	const FRerouteResult Result = RouteEdge(Fixture, Edge, Obstacles, Settings);
	if (!Result.Diagnostics.IsEmpty())
	{
		AddInfo(TEXT("Narrow-route diagnostics: ") + FString::Join(Result.Diagnostics, TEXT(" | ")));
	}

	TestEqual(TEXT("the obstructed narrow forward wire is routed"), Result.RoutedWires, 1);
	TestFalse(TEXT("the narrow route preserves topology safety"), Result.HasFatalError());
	TestTrue(TEXT("the narrow route reaches its destination"), GetGeneratedKnots(*Fixture.Graph).Num() >= 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteNarrowDataKnotCollisionTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.NarrowDataRouteSkipsOverlappingKnotPlan",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteNarrowDataKnotCollisionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	FRerouteEdge Edge = MakeEdge(Fixture, TEXT("Data.Narrow.KnotCollision"), FVector2D(0.0, 100.0), FVector2D(90.0, 200.0));
	Edge.bExecution = false;
	Edge.RankSpan = 3;
	FRerouteSettings Settings;
	Settings.bRouteDataWires = true;
	Settings.LongDataWireRankThreshold = 3;
	Settings.ChannelSpacing = 32.0;
	Settings.MaxKnotsPerWire = 6;
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);
	const FRerouteResult Result = RouteEdge(Fixture, Edge, {}, Settings);

	TestEqual(TEXT("a route whose knot rectangles overlap is rejected"), Result.RoutedWires, 0);
	TestEqual(TEXT("the rejected route creates no knots"), Result.CreatedKnots, 0);
	TestTrue(
		TEXT("the rejected route preserves the original direct link"), HasDirectLink(*Fixture.Source, *Fixture.Destination)
	);
	TestFalse(TEXT("the rejected route leaves the package clean"), Fixture.Graph->GetOutermost()->IsDirty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteStableGuidAndMetadataTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.GeneratedIdentityIsStableAndTagged",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteStableGuidAndMetadataTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FString StableKey = TEXT("Stable.LogicalEdge");
	FRouteFixture FirstFixture = MakeBackwardFixture();
	FRouteFixture SecondFixture = MakeBackwardFixture();
	const FRerouteEdge FirstEdge = MakeEdge(FirstFixture, StableKey);
	const FRerouteEdge SecondEdge = MakeEdge(SecondFixture, StableKey);
	const FRerouteResult FirstResult = RouteEdge(FirstFixture, FirstEdge);
	const FRerouteResult SecondResult = RouteEdge(SecondFixture, SecondEdge);
	TArray<UK2Node_Knot*> FirstKnots = GetGeneratedKnots(*FirstFixture.Graph);
	TArray<UK2Node_Knot*> SecondKnots = GetGeneratedKnots(*SecondFixture.Graph);

	TestTrue(TEXT("first deterministic route succeeds"), FirstResult.WasModified());
	TestTrue(TEXT("second deterministic route succeeds"), SecondResult.WasModified());
	TestEqual(TEXT("equivalent routes have the same knot count"), FirstKnots.Num(), SecondKnots.Num());
	for (int32 Index = 0; Index < FMath::Min(FirstKnots.Num(), SecondKnots.Num()); ++Index)
	{
		UK2Node_Knot* FirstKnot = FirstKnots[Index];
		UK2Node_Knot* SecondKnot = SecondKnots[Index];
		FMetaData& FirstMetaData = FirstKnot->GetOutermost()->GetMetaData();
		TestEqual(FString::Printf(TEXT("knot %d has a stable GUID"), Index), FirstKnot->NodeGuid, SecondKnot->NodeGuid);
		TestEqual(
			FString::Printf(TEXT("knot %d records its logical edge"), Index),
			FirstMetaData.GetValue(FirstKnot, LogicalEdgeMetadataKey),
			StableKey
		);
		TestEqual(
			FString::Printf(TEXT("knot %d records its route ordinal"), Index),
			FCString::Atoi(*FirstMetaData.GetValue(FirstKnot, RouteOrdinalMetadataKey)),
			Index
		);
		TestEqual(
			FString::Printf(TEXT("knot %d carries its canonical GUID as the generated marker"), Index),
			FirstMetaData.GetValue(FirstKnot, GeneratedRerouteMetadataKey),
			FirstKnot->NodeGuid.ToString(EGuidFormats::Digits)
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteGeneratedMarkerAuthenticationTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.GeneratedMarkerRequiresExactLiveNodeGuid",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteGeneratedMarkerAuthenticationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FString StableKey = TEXT("Authenticated.LogicalEdge");
	FRouteFixture Fixture = MakeBackwardFixture();
	const FRerouteResult Result = RouteEdge(Fixture, MakeEdge(Fixture, StableKey));
	TArray<UK2Node_Knot*> GeneratedKnots = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, StableKey);
	TestTrue(TEXT("the authentication fixture creates a route"), Result.WasModified());
	if (GeneratedKnots.IsEmpty())
	{
		AddError(TEXT("the authentication fixture produced no generated knots"));
		return true;
	}

	UK2Node_Knot* CopiedMarkerKnot = AddKnot(*Fixture.Graph, FVector2D(800.0, 400.0));
	FMetaData& MetaData = Fixture.Graph->GetOutermost()->GetMetaData();
	MetaData.SetValue(
		CopiedMarkerKnot, GeneratedRerouteMetadataKey, *MetaData.GetValue(GeneratedKnots[0], GeneratedRerouteMetadataKey)
	);
	MetaData.SetValue(CopiedMarkerKnot, LogicalEdgeMetadataKey, *StableKey);
	MetaData.SetValue(CopiedMarkerKnot, RouteOrdinalMetadataKey, TEXT("0"));
	TestFalse(
		TEXT("a stale or copied marker cannot authenticate a knot with a different live GUID"),
		FK2RerouteRouter::IsGeneratedRerouteNode(CopiedMarkerKnot)
	);
	TestFalse(
		TEXT("a stale or copied marker cannot expose formatter route ownership"),
		FK2RerouteRouter::GeneratedRouteKeyOf(CopiedMarkerKnot).IsSet()
	);

	const TOptional<FK2RerouteRouter::FGeneratedRoute> Recovered =
		FK2RerouteRouter::FindGeneratedRoute(*Fixture.Graph, StableKey);
	TestTrue(TEXT("the unauthenticated copied marker is ignored when recovering the authentic chain"), Recovered.IsSet());
	TestEqual(
		TEXT("only the authentic knots are recovered"),
		Recovered.IsSet() ? Recovered->Knots.Num() : INDEX_NONE,
		GeneratedKnots.Num()
	);

	const FString OriginalOrdinal = MetaData.GetValue(GeneratedKnots[0], RouteOrdinalMetadataKey);
	MetaData.SetValue(GeneratedKnots[0], RouteOrdinalMetadataKey, TEXT("00"));
	TestFalse(
		TEXT("a parseable but non-canonical route ordinal is rejected"),
		FK2RerouteRouter::FindGeneratedRoute(*Fixture.Graph, StableKey).IsSet()
	);
	MetaData.SetValue(GeneratedKnots[0], RouteOrdinalMetadataKey, *OriginalOrdinal);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteCompetingRoutesTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.CompetingRoutesReserveDistinctDeterministicChannels",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteCompetingRoutesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRerouteSettings Settings;
	Settings.ChannelSpacing = 48.0;
	FCompetingRouteFixture CanonicalFixture = MakeCompetingRouteFixture(EEdgeOrder::Canonical);
	const FRerouteResult CanonicalResult = FK2RerouteRouter::Route(
		*CanonicalFixture.Graph, CanonicalFixture.Edges, TConstArrayView<FRerouteObstacle>(), CanonicalFixture.Scope, Settings, 16.0
	);
	TArray<UK2Node_Knot*> FirstRoute = GetGeneratedKnotsForLogicalEdge(*CanonicalFixture.Graph, TEXT("Competing.A"));
	TArray<UK2Node_Knot*> SecondRoute = GetGeneratedKnotsForLogicalEdge(*CanonicalFixture.Graph, TEXT("Competing.B"));

	TestEqual(TEXT("both competing logical wires are routed"), CanonicalResult.RoutedWires, 2);
	TestEqual(TEXT("no competing logical wire is skipped"), CanonicalResult.SkippedWires, 0);
	TestFalse(TEXT("competing routes preserve topology safety"), CanonicalResult.HasFatalError());
	TestEqual(TEXT("first competing route has four bends"), FirstRoute.Num(), 4);
	TestEqual(TEXT("second competing route has four bends"), SecondRoute.Num(), 4);
	if (FirstRoute.Num() == 4 && SecondRoute.Num() == 4)
	{
		const double RequiredXSeparation = 42.0 + Settings.ChannelSpacing;
		const double RequiredYSeparation = 24.0 + Settings.ChannelSpacing;
		for (UK2Node_Knot* FirstKnot : FirstRoute)
		{
			for (UK2Node_Knot* SecondKnot : SecondRoute)
			{
				const FVector2D Delta = (GetKnotCenter(*FirstKnot) - GetKnotCenter(*SecondKnot)).GetAbs();
				TestTrue(
					TEXT("reserved routes keep every generated knot box separated"),
					Delta.X + UE_DOUBLE_SMALL_NUMBER >= RequiredXSeparation
						|| Delta.Y + UE_DOUBLE_SMALL_NUMBER >= RequiredYSeparation
				);
			}
		}
		TestTrue(
			TEXT("competing wires occupy distinct horizontal channels"),
			FMath::Abs(GetKnotCenter(*FirstRoute[1]).Y - GetKnotCenter(*SecondRoute[1]).Y) >= Settings.ChannelSpacing
		);
	}

	FCompetingRouteFixture ReversedFixture = MakeCompetingRouteFixture(EEdgeOrder::Reversed);
	const FRerouteResult ReversedResult = FK2RerouteRouter::Route(
		*ReversedFixture.Graph, ReversedFixture.Edges, TConstArrayView<FRerouteObstacle>(), ReversedFixture.Scope, Settings, 16.0
	);
	TestEqual(TEXT("reversed input still routes both wires"), ReversedResult.RoutedWires, 2);
	for (const FString StableKey : { FString(TEXT("Competing.A")), FString(TEXT("Competing.B")) })
	{
		const TArray<UK2Node_Knot*> CanonicalKnots = GetGeneratedKnotsForLogicalEdge(*CanonicalFixture.Graph, StableKey);
		const TArray<UK2Node_Knot*> ReversedKnots = GetGeneratedKnotsForLogicalEdge(*ReversedFixture.Graph, StableKey);
		TestEqual(
			FString::Printf(TEXT("%s knot count is insertion-order invariant"), *StableKey),
			CanonicalKnots.Num(),
			ReversedKnots.Num()
		);
		for (int32 Index = 0; Index < FMath::Min(CanonicalKnots.Num(), ReversedKnots.Num()); ++Index)
		{
			TestEqual(
				FString::Printf(TEXT("%s knot %d position is insertion-order invariant"), *StableKey, Index),
				GetKnotCenter(*CanonicalKnots[Index]),
				GetKnotCenter(*ReversedKnots[Index])
			);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteDirectExecutionCrossingTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.DirectExecutionCrossingRoutesDeterministically",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteDirectExecutionCrossingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FRerouteSettings Settings;
	FCrossingRouteFixture CanonicalFixture = MakeCrossingRouteFixture(ESecondWireKind::Execution, EEdgeOrder::Canonical);
	const FRerouteResult CanonicalResult = FK2RerouteRouter::Route(
		*CanonicalFixture.Graph, CanonicalFixture.Edges, TConstArrayView<FRerouteObstacle>(), CanonicalFixture.Scope, Settings, 16.0
	);
	const int32 RemainingCanonicalDirectLinks =
		(HasDirectLink(*CanonicalFixture.FirstSource, *CanonicalFixture.FirstDestination) ? 1 : 0)
		+ (HasDirectLink(*CanonicalFixture.SecondSource, *CanonicalFixture.SecondDestination) ? 1 : 0);
	TestTrue(TEXT("at least one crossing execution baseline is routed"), CanonicalResult.RoutedWires >= 1);
	TestTrue(TEXT("a crossing direct link is replaced"), RemainingCanonicalDirectLinks < 2);
	TestTrue(
		TEXT("the lexically earlier equal-priority execution baseline remains direct"),
		HasDirectLink(*CanonicalFixture.FirstSource, *CanonicalFixture.FirstDestination)
	);
	TestFalse(
		TEXT("the lexically later equal-priority execution wire yields"),
		HasDirectLink(*CanonicalFixture.SecondSource, *CanonicalFixture.SecondDestination)
	);
	TestTrue(
		TEXT("crossing execution routing creates authenticated knots"),
		!GetGeneratedKnots(*CanonicalFixture.Graph).IsEmpty()
	);
	TestFalse(TEXT("crossing execution routing preserves topology safety"), CanonicalResult.HasFatalError());

	FCrossingRouteFixture ReversedFixture = MakeCrossingRouteFixture(ESecondWireKind::Execution, EEdgeOrder::Reversed);
	const FRerouteResult ReversedResult = FK2RerouteRouter::Route(
		*ReversedFixture.Graph, ReversedFixture.Edges, TConstArrayView<FRerouteObstacle>(), ReversedFixture.Scope, Settings, 16.0
	);
	TestEqual(
		TEXT("crossing execution routing count is insertion-order invariant"),
		ReversedResult.RoutedWires,
		CanonicalResult.RoutedWires
	);
	for (const FString StableKey : { FString(TEXT("Crossing.Execution")), FString(TEXT("Crossing.OtherExecution")) })
	{
		const TArray<UK2Node_Knot*> CanonicalKnots = GetGeneratedKnotsForLogicalEdge(*CanonicalFixture.Graph, StableKey);
		const TArray<UK2Node_Knot*> ReversedKnots = GetGeneratedKnotsForLogicalEdge(*ReversedFixture.Graph, StableKey);
		TestEqual(
			FString::Printf(TEXT("%s generated knot count is insertion-order invariant"), *StableKey),
			ReversedKnots.Num(),
			CanonicalKnots.Num()
		);
		for (int32 Index = 0; Index < FMath::Min(CanonicalKnots.Num(), ReversedKnots.Num()); ++Index)
		{
			TestEqual(
				FString::Printf(TEXT("%s knot %d position is insertion-order invariant"), *StableKey, Index),
				GetKnotCenter(*ReversedKnots[Index]),
				GetKnotCenter(*CanonicalKnots[Index])
			);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteMixedCrossingPolicyTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.DataCrossingYieldsToExecutionSpine",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteMixedCrossingPolicyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FCrossingRouteFixture Fixture = MakeCrossingRouteFixture(ESecondWireKind::Data);
	const FRerouteSettings Settings;
	const FRerouteResult Result = FK2RerouteRouter::Route(
		*Fixture.Graph, Fixture.Edges, TConstArrayView<FRerouteObstacle>(), Fixture.Scope, Settings, 16.0
	);

	TestEqual(TEXT("only the crossing data wire is routed"), Result.RoutedWires, 1);
	TestTrue(
		TEXT("the primary execution spine remains direct"), HasDirectLink(*Fixture.FirstSource, *Fixture.FirstDestination)
	);
	TestFalse(
		TEXT("the data wire yields to the execution spine"), HasDirectLink(*Fixture.SecondSource, *Fixture.SecondDestination)
	);
	TestTrue(
		TEXT("the replacement knots belong to the data wire"),
		!GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, TEXT("Crossing.Data")).IsEmpty()
	);
	TestTrue(
		TEXT("the execution spine receives no generated knots"),
		GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, TEXT("Crossing.Execution")).IsEmpty()
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSharedTerminalCrossingExemptionTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.SharedTerminalFanOutDoesNotTriggerRouting",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSharedTerminalCrossingExemptionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UEdGraph* Graph = MakeGraph();
	UK2Node_Knot* Source = AddKnot(*Graph, FVector2D(0.0, 100.0));
	UK2Node_Knot* TopDestination = AddKnot(*Graph, FVector2D(400.0, 0.0));
	UK2Node_Knot* BottomDestination = AddKnot(*Graph, FVector2D(400.0, 200.0));
	Connect(*Graph, *Source, *TopDestination);
	Connect(*Graph, *Source, *BottomDestination);

	FRerouteEdge TopEdge;
	TopEdge.OutputPin = Source->GetOutputPin();
	TopEdge.InputPin = TopDestination->GetInputPin();
	TopEdge.OutputAnchor = FVector2D(0.0, 100.0);
	TopEdge.InputAnchor = FVector2D(400.0, 0.0);
	TopEdge.StableKey = TEXT("SharedTerminal.Top");
	TopEdge.bExecution = true;
	FRerouteEdge BottomEdge;
	BottomEdge.OutputPin = Source->GetOutputPin();
	BottomEdge.InputPin = BottomDestination->GetInputPin();
	BottomEdge.OutputAnchor = FVector2D(0.0, 100.0);
	BottomEdge.InputAnchor = FVector2D(400.0, 200.0);
	BottomEdge.StableKey = TEXT("SharedTerminal.Bottom");
	BottomEdge.bExecution = true;
	const TArray<FRerouteEdge> Edges = { TopEdge, BottomEdge };
	const TSet<UEdGraphNode*> Scope = { Source, TopDestination, BottomDestination };
	const FRerouteSettings Settings;
	const FRerouteResult Result =
		FK2RerouteRouter::Route(*Graph, Edges, TConstArrayView<FRerouteObstacle>(), Scope, Settings, 16.0);

	TestEqual(TEXT("a legitimate shared-terminal fan-out is not routed"), Result.RoutedWires, 0);
	TestTrue(TEXT("the top fan-out branch stays direct"), HasDirectLink(*Source, *TopDestination));
	TestTrue(TEXT("the bottom fan-out branch stays direct"), HasDirectLink(*Source, *BottomDestination));
	TestTrue(TEXT("the terminal exemption creates no knots"), GetGeneratedKnots(*Graph).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ReroutePlanningBudgetTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.DensePlanningBudgetIsBoundedAndDeterministic",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ReroutePlanningBudgetTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRerouteSettings Settings;
	Settings.PlanningWorkBudget = 5;
	FDenseRouteFixture CanonicalFixture = MakeDenseRouteFixture(EEdgeOrder::Canonical);
	const FRerouteResult CanonicalResult = FK2RerouteRouter::Route(
		*CanonicalFixture.Graph, CanonicalFixture.Edges, TConstArrayView<FRerouteObstacle>(), CanonicalFixture.Scope, Settings, 16.0
	);
	TestTrue(TEXT("the dense pass reports planning-budget exhaustion"), CanonicalResult.bPlanningBudgetExhausted);
	TestEqual(TEXT("budget exhaustion installs no routes"), CanonicalResult.RoutedWires, 0);
	TestEqual(TEXT("budget exhaustion creates no knots"), CanonicalResult.CreatedKnots, 0);
	TestTrue(TEXT("every wire that exhausts its fair share is reported as skipped"), CanonicalResult.SkippedWires > 0);
	TestEqual(
		TEXT("every exhausted fair share emits one deterministic diagnostic"),
		CanonicalResult.Diagnostics.Num(),
		CanonicalResult.SkippedWires
	);
	for (const FString& Diagnostic : CanonicalResult.Diagnostics)
	{
		TestTrue(TEXT("each diagnostic identifies its deterministic dense edge"), Diagnostic.Contains(TEXT("Dense.")));
		TestTrue(
			TEXT("each diagnostic identifies work-budget exhaustion"),
			Diagnostic.Contains(TEXT("work budget was exhausted"))
		);
	}
	for (int32 Index = 0; Index < CanonicalFixture.Sources.Num(); ++Index)
	{
		TestTrue(
			FString::Printf(TEXT("dense direct wire %d remains unchanged"), Index),
			HasDirectLink(*CanonicalFixture.Sources[Index], *CanonicalFixture.Destinations[Index])
		);
	}

	FDenseRouteFixture ReversedFixture = MakeDenseRouteFixture(EEdgeOrder::Reversed);
	const FRerouteResult ReversedResult = FK2RerouteRouter::Route(
		*ReversedFixture.Graph, ReversedFixture.Edges, TConstArrayView<FRerouteObstacle>(), ReversedFixture.Scope, Settings, 16.0
	);
	TestTrue(TEXT("reversed dense input exhausts the same bounded budget"), ReversedResult.bPlanningBudgetExhausted);
	TestEqual(
		TEXT("reversed dense input emits the same diagnostic count"),
		ReversedResult.Diagnostics.Num(),
		CanonicalResult.Diagnostics.Num()
	);
	if (ReversedResult.Diagnostics.Num() == CanonicalResult.Diagnostics.Num())
	{
		for (int32 Index = 0; Index < CanonicalResult.Diagnostics.Num(); ++Index)
		{
			TestEqual(
				*FString::Printf(TEXT("fair-share diagnostic %d is insertion-order invariant"), Index),
				ReversedResult.Diagnostics[Index],
				CanonicalResult.Diagnostics[Index]
			);
		}
	}
	TestEqual(TEXT("reversed dense input also creates no knots"), ReversedResult.CreatedKnots, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteFutureBaselineReservationTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.LaterDirectBaselineConstrainsEarlierRoute",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteFutureBaselineReservationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FCompetingRouteFixture Fixture = MakeCompetingRouteFixture(EEdgeOrder::Canonical);
	FRerouteEdge& RoutedEdge = Fixture.Edges[0];
	RoutedEdge.StableKey = TEXT("A.Route");
	RoutedEdge.OutputAnchor = FVector2D(400.0, 100.0);
	RoutedEdge.InputAnchor = FVector2D(100.0, 100.0);
	FRerouteEdge& LaterBaseline = Fixture.Edges[1];
	LaterBaseline.StableKey = TEXT("Z.Baseline");
	LaterBaseline.OutputAnchor = FVector2D(0.0, 0.0);
	LaterBaseline.InputAnchor = FVector2D(400.0, 8.0);
	FRerouteSettings Settings;
	Settings.ChannelSpacing = 48.0;
	const FRerouteResult Result = FK2RerouteRouter::Route(
		*Fixture.Graph, Fixture.Edges, TConstArrayView<FRerouteObstacle>(), Fixture.Scope, Settings, 16.0
	);
	const TArray<UK2Node_Knot*> RoutedKnots = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, TEXT("A.Route"));

	TestEqual(TEXT("only the obstructed/backward logical edge is routed"), Result.RoutedWires, 1);
	TestTrue(
		TEXT("the lexically later angled baseline remains direct"),
		LaterBaseline.OutputPin->LinkedTo.Contains(LaterBaseline.InputPin)
	);
	if (RoutedKnots.Num() >= 3)
	{
		TestTrue(
			TEXT("the earlier route avoids crowding the angled baseline's top channel"),
			GetKnotCenter(*RoutedKnots[1]).Y > RoutedEdge.OutputAnchor.Y
		);
	}
	else
	{
		AddError(TEXT("the constrained route did not create its expected channel bends"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteExistingRouteReservationTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.ExistingGeneratedRouteReservesItsChannel",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteExistingRouteReservationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRerouteSettings Settings;
	Settings.ChannelSpacing = 48.0;
	FCompetingRouteFixture Fixture = MakeCompetingRouteFixture(EEdgeOrder::Canonical);
	const FRerouteResult FirstResult = FK2RerouteRouter::Route(
		*Fixture.Graph, MakeArrayView(&Fixture.Edges[0], 1), TConstArrayView<FRerouteObstacle>(), Fixture.Scope, Settings, 16.0
	);
	TestEqual(TEXT("the first pass installs one route"), FirstResult.RoutedWires, 1);

	FRerouteEdge ExistingRoute = Fixture.Edges[0];
	ExistingRoute.bExistingGeneratedRoute = true;
	TOptional<FK2RerouteRouter::FGeneratedRoute> Existing =
		FK2RerouteRouter::FindGeneratedRoute(*Fixture.Graph, ExistingRoute.StableKey);
	TestTrue(TEXT("the first route can be recovered in stable ordinal order"), Existing.IsSet());
	const TArray<UEdGraphNode*> ExistingKnots = Existing.IsSet() ? Existing->Knots : TArray<UEdGraphNode*>();
	ExistingRoute.PreferredWaypoints = Existing.IsSet() ? Existing->Waypoints : TArray<FVector2D>();
	TArray<FRerouteEdge> SecondPassEdges = { Fixture.Edges[1], ExistingRoute };
	const FRerouteResult SecondResult = FK2RerouteRouter::Route(
		*Fixture.Graph, SecondPassEdges, TConstArrayView<FRerouteObstacle>(), Fixture.Scope, Settings, 16.0
	);
	const TArray<UK2Node_Knot*> FirstRoute = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, TEXT("Competing.A"));
	const TArray<UK2Node_Knot*> SecondRoute = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, TEXT("Competing.B"));

	TestEqual(TEXT("the second pass installs only the new logical route"), SecondResult.RoutedWires, 1);
	TestEqual(TEXT("the recovered route is a reservation, not a skipped wire"), SecondResult.SkippedWires, 0);
	TestEqual(TEXT("the existing route is not extended"), FirstRoute.Num(), ExistingKnots.Num());
	if (FirstRoute.Num() >= 2 && SecondRoute.Num() >= 2)
	{
		TestTrue(
			TEXT("the new route avoids the recovered route's occupied horizontal channel"),
			FMath::Abs(GetKnotCenter(*FirstRoute[1]).Y - GetKnotCenter(*SecondRoute[1]).Y) >= Settings.ChannelSpacing
		);
	}
	else
	{
		AddError(TEXT("both logical routes must retain enough knots to compare their occupied channels"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ReroutePreferredWaypointsTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.PreferredCoreWaypointsAreHonored",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ReroutePreferredWaypointsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	FRerouteEdge Edge = MakeEdge(Fixture, TEXT("Preferred.LogicalEdge"), FVector2D(0.0, 100.0), FVector2D(400.0, 100.0));
	Edge.PreferredWaypoints = {
		FVector2D(64.0, 100.0),
		FVector2D(64.0, 200.0),
		FVector2D(336.0, 200.0),
		FVector2D(336.0, 100.0),
	};
	Edge.bValidatePreferredWaypointsOnly = true;
	const FRerouteResult Result = RouteEdge(Fixture, Edge);
	const TArray<UK2Node_Knot*> Knots = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, TEXT("Preferred.LogicalEdge"));

	TestEqual(TEXT("preferred route is installed"), Result.RoutedWires, 1);
	TestEqual(TEXT("preferred route retains all four meaningful bends"), Knots.Num(), Edge.PreferredWaypoints.Num());
	for (int32 Index = 0; Index < FMath::Min(Knots.Num(), Edge.PreferredWaypoints.Num()); ++Index)
	{
		TestEqual(
			FString::Printf(TEXT("preferred waypoint %d is retained"), Index),
			GetKnotCenter(*Knots[Index]),
			Edge.PreferredWaypoints[Index]
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteUnsafeMandatoryWaypointsTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.UnsafeExternalWaypointsAreRejectedNotSubstituted",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteUnsafeMandatoryWaypointsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	FRerouteEdge Edge =
		MakeEdge(Fixture, TEXT("Preferred.Unsafe.External"), FVector2D(0.0, 100.0), FVector2D(400.0, 100.0));
	Edge.PreferredWaypoints = {
		FVector2D(64.0, 100.0),
		FVector2D(64.0, 200.0),
		FVector2D(336.0, 200.0),
		FVector2D(336.0, 100.0),
	};
	Edge.bValidatePreferredWaypointsOnly = true;
	UK2Node_Knot* ObstacleNode = AddKnot(*Fixture.Graph, FVector2D(200.0, 200.0));
	FRerouteObstacle Obstacle;
	Obstacle.Node = ObstacleNode;
	Obstacle.Bounds = FBox2D(FVector2D(150.0, 150.0), FVector2D(250.0, 250.0));

	const FRerouteResult Result = RouteEdge(Fixture, Edge, MakeArrayView(&Obstacle, 1));
	TestEqual(TEXT("the unsafe external proposal is not replaced by a native route"), Result.RoutedWires, 0);
	TestEqual(TEXT("the rejected proposal is reported as skipped"), Result.SkippedWires, 1);
	TestTrue(TEXT("the original direct topology remains intact"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestEqual(
		TEXT("no generated route knots were installed"),
		GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, TEXT("Preferred.Unsafe.External")).Num(),
		0
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteStraightPreferredRouteTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.StraightCoreHintDoesNotCreateDogleg",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteStraightPreferredRouteTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	FRerouteEdge Edge =
		MakeEdge(Fixture, TEXT("Preferred.Straight.LogicalEdge"), FVector2D(0.0, 100.0), FVector2D(400.0, 100.0));
	Edge.PreferredWaypoints = { FVector2D(128.0, 100.0), FVector2D(256.0, 100.0) };
	const int32 NodeCountBefore = Fixture.Graph->Nodes.Num();
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);
	const FRerouteResult Result = RouteEdge(Fixture, Edge);

	TestFalse(TEXT("a collinear core hint leaves a clear execution wire direct"), Result.WasModified());
	TestEqual(TEXT("a collinear core hint creates no reroute nodes"), Fixture.Graph->Nodes.Num(), NodeCountBefore);
	TestTrue(
		TEXT("the clear execution edge remains directly connected"), HasDirectLink(*Fixture.Source, *Fixture.Destination)
	);
	TestFalse(TEXT("the no-op does not dirty the package"), Fixture.Graph->GetOutermost()->IsDirty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteMalformedDestinationFanInTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.MalformedDestinationFanInIsNeverRewritten",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteMalformedDestinationFanInTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	UK2Node_Knot* OtherSource = AddKnot(*Fixture.Graph, FVector2D(400.0, 260.0));
	OtherSource->GetOutputPin()->MakeLinkTo(Fixture.Destination->GetInputPin(), false);
	const int32 NodeCountBefore = Fixture.Graph->Nodes.Num();
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);
	const FRerouteResult Result = RouteEdge(Fixture, MakeEdge(Fixture, TEXT("Malformed.FanIn")));

	TestFalse(TEXT("a malformed destination fan-in is not rewritten"), Result.WasModified());
	TestEqual(TEXT("no staging nodes survive the rejected rewrite"), Fixture.Graph->Nodes.Num(), NodeCountBefore);
	TestTrue(TEXT("the requested direct relationship is preserved"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestTrue(TEXT("the unrelated malformed relationship is preserved"), HasDirectLink(*OtherSource, *Fixture.Destination));
	TestEqual(TEXT("both original destination references remain"), Fixture.Destination->GetInputPin()->LinkedTo.Num(), 2);
	TestFalse(TEXT("the preflight rejection leaves a clean package clean"), Fixture.Graph->GetOutermost()->IsDirty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteBoundaryFailureRollbackTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.BoundaryFailureLeavesExactOriginalTopology",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteBoundaryFailureRollbackTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UEdGraph* Graph = MakeGraph();
	UK2Node_Knot* First = AddKnot(*Graph, FVector2D(400.0, 100.0));
	UK2Node_Knot* Second = AddKnot(*Graph, FVector2D(100.0, 100.0));
	UEdGraphPin* FirstInput = First->GetInputPin();
	UEdGraphPin* SecondInput = Second->GetInputPin();
	FirstInput->MakeLinkTo(SecondInput, false);
	const int32 NodeCountBefore = Graph->Nodes.Num();
	Graph->GetOutermost()->SetDirtyFlag(false);

	FRerouteEdge Edge;
	Edge.OutputPin = FirstInput;
	Edge.InputPin = SecondInput;
	Edge.OutputAnchor = FVector2D(400.0, 100.0);
	Edge.InputAnchor = FVector2D(100.0, 100.0);
	Edge.StableKey = TEXT("Rollback.InvalidBoundary");
	Edge.bExecution = true;
	TSet<UEdGraphNode*> Scope = { First, Second };
	const FRerouteSettings Settings;
	const FRerouteResult Result = FK2RerouteRouter::Route(
		*Graph, MakeArrayView(&Edge, 1), TConstArrayView<FRerouteObstacle>(), Scope, Settings, 16.0
	);

	TestEqual(TEXT("schema-rejected boundary route is skipped"), Result.SkippedWires, 1);
	TestEqual(TEXT("failed staging leaves no generated knots"), Result.CreatedKnots, 0);
	TestEqual(TEXT("failed staging removes every staged graph node"), Graph->Nodes.Num(), NodeCountBefore);
	TestFalse(TEXT("preflight rejection preserves topology without a fatal error"), Result.HasFatalError());
	TestFalse(TEXT("fully restored failure leaves a previously clean package clean"), Graph->GetOutermost()->IsDirty());
	TestEqual(TEXT("first pin has exactly one restored reference"), FirstInput->LinkedTo.Num(), 1);
	TestEqual(TEXT("second pin has exactly one restored reference"), SecondInput->LinkedTo.Num(), 1);
	TestTrue(TEXT("first pin references the exact original peer"), FirstInput->LinkedTo.Contains(SecondInput));
	TestTrue(TEXT("second pin reciprocally references the exact original peer"), SecondInput->LinkedTo.Contains(FirstInput));
	TestTrue(
		TEXT("diagnostic confirms the original link was never replaced"),
		Result.Diagnostics.Num() == 1 && Result.Diagnostics[0].Contains(TEXT("never replaced"))
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteRenderedGeometryTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.RenderedGeometryPrimitives",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteRenderedGeometryTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const TArray<FVector2D> LogicalPoints = { FVector2D(0.0, 0.0), FVector2D(200.0, 100.0), FVector2D(400.0, 200.0) };
	const TArray<FVector2D> RenderedPoints = FK2RerouteRouter::BuildRenderedPolyline(LogicalPoints);
	TestTrue(
		TEXT("the rendered spline retains its output anchor"),
		RenderedPoints.Num() >= 3 && RenderedPoints[0] == LogicalPoints[0]
	);
	TestTrue(
		TEXT("the rendered spline retains its input anchor"),
		RenderedPoints.Num() >= 3 && RenderedPoints.Last() == LogicalPoints.Last()
	);
	TestTrue(TEXT("the logical reroute waypoint remains on the rendered path"), RenderedPoints.Contains(LogicalPoints[1]));
	for (const FVector2D& Point : RenderedPoints)
	{
		TestTrue(TEXT("every rendered spline point is finite"), FMath::IsFinite(Point.X) && FMath::IsFinite(Point.Y));
	}

	const TArray<FVector2D> Rising = { FVector2D(0.0, 0.0), FVector2D(100.0, 100.0) };
	const TArray<FVector2D> Falling = { FVector2D(0.0, 100.0), FVector2D(100.0, 0.0) };
	const TArray<FVector2D> Parallel = { FVector2D(0.0, 150.0), FVector2D(100.0, 150.0) };
	TestTrue(
		TEXT("rendered-polyline intersection detects a crossing"),
		FK2RerouteRouter::RenderedPolylinesIntersect(Rising, Falling)
	);
	TestFalse(
		TEXT("rendered-polyline intersection leaves separated paths alone"),
		FK2RerouteRouter::RenderedPolylinesIntersect(Rising, Parallel)
	);
	const TArray<FVector2D> DegeneratePoint = { FVector2D(50.0, 50.0), FVector2D(50.0, 50.0) };
	TestTrue(
		TEXT("a degenerate point on a segment intersects in point-first order"),
		FK2RerouteRouter::RenderedPolylinesIntersect(DegeneratePoint, Falling)
	);
	TestTrue(
		TEXT("a degenerate point on a segment intersects in segment-first order"),
		FK2RerouteRouter::RenderedPolylinesIntersect(Falling, DegeneratePoint)
	);
	const TArray<FVector2D> SharedStartA = { FVector2D(0.0, 0.0), FVector2D(50.0, 50.0), FVector2D(100.0, 100.0) };
	const TArray<FVector2D> SharedStartDiverges = { FVector2D(0.0, 0.0), FVector2D(50.0, -50.0), FVector2D(100.0, -100.0) };
	const TArray<FVector2D> SharedStartRecrosses = {
		FVector2D(0.0, 0.0), FVector2D(50.0, -50.0), FVector2D(75.0, 75.0), FVector2D(100.0, -100.0)
	};
	const TArray<FVector2D> SharedStartReturnsToTerminal = {
		FVector2D(0.0, 0.0), FVector2D(50.0, -50.0), FVector2D(0.0, 0.0), FVector2D(100.0, -100.0)
	};
	const TArray<FVector2D> SharedTerminal = { FVector2D(0.0, 0.0) };
	TestFalse(
		TEXT("an exact shared-pin touch is ignored when the paths then diverge"),
		FK2RerouteRouter::RenderedPolylinesIntersectExceptAtSharedTerminals(SharedStartA, SharedStartDiverges, SharedTerminal)
	);
	TestTrue(
		TEXT("ignoring a shared pin does not hide a later interior recrossing"),
		FK2RerouteRouter::RenderedPolylinesIntersectExceptAtSharedTerminals(SharedStartA, SharedStartRecrosses, SharedTerminal)
	);
	TestTrue(
		TEXT("a later return to the exact shared-terminal coordinate still counts"),
		FK2RerouteRouter::RenderedPolylinesIntersectExceptAtSharedTerminals(SharedStartA, SharedStartReturnsToTerminal, SharedTerminal)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteStationaryReservationTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.StationaryContextWireIsReservationNotSkip",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteStationaryReservationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	FRerouteEdge Edge = MakeEdge(Fixture, TEXT("Stationary.Context"));
	Edge.bReservationOnly = true;
	const TSet<UEdGraphNode*> EmptyScope;
	const FRerouteSettings Settings;
	const FRerouteResult Result = FK2RerouteRouter::Route(
		*Fixture.Graph, MakeArrayView(&Edge, 1), TConstArrayView<FRerouteObstacle>(), EmptyScope, Settings, 16.0
	);

	TestFalse(TEXT("a stationary context wire is not modified"), Result.WasModified());
	TestEqual(TEXT("a stationary context wire is not reported as skipped"), Result.SkippedWires, 0);
	TestTrue(TEXT("the stationary direct relationship remains intact"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteCrossingPairMonotonicityTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.RouteCannotIntroduceNewCrossingPair",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteCrossingPairMonotonicityTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	UK2Node_Knot* BarrierSource = AddKnot(*Fixture.Graph, FVector2D(200.0, 0.0));
	UK2Node_Knot* BarrierDestination = AddKnot(*Fixture.Graph, FVector2D(300.0, 0.0));
	TestTrue(TEXT("the stationary barrier wire was created"), Connect(*Fixture.Graph, *BarrierSource, *BarrierDestination));

	FRerouteEdge Target = MakeEdge(Fixture, TEXT("A.MonotonicTarget"));
	Target.PreferredWaypoints = { FVector2D(400.0, 0.0), FVector2D(100.0, 0.0) };
	FRerouteEdge Barrier;
	Barrier.OutputPin = BarrierSource->GetOutputPin();
	Barrier.InputPin = BarrierDestination->GetInputPin();
	Barrier.OutputAnchor = FVector2D(200.0, 0.0);
	Barrier.InputAnchor = FVector2D(300.0, 0.0);
	Barrier.StableKey = TEXT("Z.StationaryBarrier");
	Barrier.bExecution = true;
	Barrier.bReservationOnly = true;
	const TArray<FRerouteEdge> Edges = { Target, Barrier };
	const TSet<UEdGraphNode*> Scope = { Fixture.Source, Fixture.Destination };
	FRerouteSettings Settings;
	Settings.MaxKnotsPerWire = 2;
	const FRerouteResult Result =
		FK2RerouteRouter::Route(*Fixture.Graph, Edges, TConstArrayView<FRerouteObstacle>(), Scope, Settings, 16.0);

	TestFalse(TEXT("routing does not install a path that creates a new crossing pair"), Result.WasModified());
	TestEqual(TEXT("the unsafe logical wire is reported as skipped"), Result.SkippedWires, 1);
	TestTrue(TEXT("the original non-crossing target remains direct"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestTrue(TEXT("the stationary barrier remains direct"), HasDirectLink(*BarrierSource, *BarrierDestination));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteCrossingMultiplicityMonotonicityTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.RouteCannotRepeatExistingCrossingPair",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteCrossingMultiplicityMonotonicityTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UEdGraph* Graph = MakeGraph();
	UK2Node_Knot* TargetSource = AddKnot(*Graph, FVector2D(100.0, 0.0));
	UK2Node_Knot* TargetDestination = AddKnot(*Graph, FVector2D(400.0, 200.0));
	UK2Node_Knot* BarrierSource = AddKnot(*Graph, FVector2D(250.0, -100.0));
	UK2Node_Knot* BarrierDestination = AddKnot(*Graph, FVector2D(250.0, 300.0));
	TestTrue(TEXT("the target wire was created"), Connect(*Graph, *TargetSource, *TargetDestination));
	TestTrue(TEXT("the crossing barrier wire was created"), Connect(*Graph, *BarrierSource, *BarrierDestination));

	FRerouteEdge Target;
	Target.OutputPin = TargetSource->GetOutputPin();
	Target.InputPin = TargetDestination->GetInputPin();
	Target.OutputAnchor = FVector2D(100.0, 0.0);
	Target.InputAnchor = FVector2D(400.0, 200.0);
	Target.StableKey = TEXT("A.MultiplicityTarget");
	Target.bExecution = true;
	Target.PreferredWaypoints = {
		FVector2D(300.0, 0.0), FVector2D(300.0, 100.0), FVector2D(200.0, 100.0), FVector2D(200.0, 200.0)
	};

	FRerouteEdge Barrier;
	Barrier.OutputPin = BarrierSource->GetOutputPin();
	Barrier.InputPin = BarrierDestination->GetInputPin();
	Barrier.OutputAnchor = FVector2D(250.0, -100.0);
	Barrier.InputAnchor = FVector2D(250.0, 300.0);
	Barrier.StableKey = TEXT("Z.MultiplicityBarrier");
	Barrier.bExecution = true;
	Barrier.bReservationOnly = true;

	const TArray<FRerouteObstacle> Obstacles = {
		{ nullptr, FBox2D(FVector2D(245.0, -100000000000.0), FVector2D(255.0, -99999999990.0)) },
		{ nullptr, FBox2D(FVector2D(245.0, 99999999990.0),   FVector2D(255.0, 100000000000.0)) }
	};
	const TArray<FRerouteEdge> Edges = { Target, Barrier };
	const TSet<UEdGraphNode*> Scope = { TargetSource, TargetDestination };
	const FRerouteSettings Settings;
	const FReroutePlan Plan = FK2RerouteRouter::Plan(Edges, Obstacles, Scope, Settings, 16.0);

	TestFalse(TEXT("crossing-multiplicity planning stays within its work budget"), Plan.bPlanningBudgetExhausted);
	TestEqual(TEXT("the target still receives a safe generated route"), Plan.Routes.Num(), 1);
	if (Plan.Routes.Num() != 1) { return false; }

	TArray<FVector2D> PlannedPolyline;
	PlannedPolyline.Add(Target.OutputAnchor);
	PlannedPolyline.Append(Plan.Routes[0].Waypoints);
	PlannedPolyline.Add(Target.InputAnchor);
	const TArray<FVector2D> BaselinePolyline = { Target.OutputAnchor, Target.InputAnchor };
	const int32 BaselineCrossings =
		CountProperPolylineCrossings(BaselinePolyline, Barrier.OutputAnchor, Barrier.InputAnchor);
	const int32 PlannedCrossings = CountProperPolylineCrossings(PlannedPolyline, Barrier.OutputAnchor, Barrier.InputAnchor);
	TestEqual(TEXT("the direct baseline has exactly one crossing with the reserved wire"), BaselineCrossings, 1);
	TestTrue(
		TEXT("routing cannot turn one crossing with a logical wire into repeated crossings"), PlannedCrossings <= BaselineCrossings
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteEqualCountCrossingIdentityTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.RouteCannotSubstituteCrossingIdentity",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteEqualCountCrossingIdentityTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	UK2Node_Knot* BaselineBarrierSource = AddKnot(*Fixture.Graph, FVector2D(200.0, 100.0));
	UK2Node_Knot* BaselineBarrierDestination = AddKnot(*Fixture.Graph, FVector2D(300.0, 100.0));
	UK2Node_Knot* CandidateBarrierSource = AddKnot(*Fixture.Graph, FVector2D(200.0, 0.0));
	UK2Node_Knot* CandidateBarrierDestination = AddKnot(*Fixture.Graph, FVector2D(300.0, 0.0));
	TestTrue(
		TEXT("the baseline-only barrier wire was created"),
		Connect(*Fixture.Graph, *BaselineBarrierSource, *BaselineBarrierDestination)
	);
	TestTrue(
		TEXT("the candidate-only barrier wire was created"),
		Connect(*Fixture.Graph, *CandidateBarrierSource, *CandidateBarrierDestination)
	);

	FRerouteEdge Target = MakeEdge(Fixture, TEXT("M.IdentityTarget"));
	Target.PreferredWaypoints = { FVector2D(400.0, 0.0), FVector2D(100.0, 0.0) };
	FRerouteEdge BaselineBarrier;
	BaselineBarrier.OutputPin = BaselineBarrierSource->GetOutputPin();
	BaselineBarrier.InputPin = BaselineBarrierDestination->GetInputPin();
	BaselineBarrier.OutputAnchor = FVector2D(200.0, 100.0);
	BaselineBarrier.InputAnchor = FVector2D(300.0, 100.0);
	BaselineBarrier.StableKey = TEXT("A.BaselineBarrier");
	BaselineBarrier.bExecution = true;
	BaselineBarrier.bReservationOnly = true;
	FRerouteEdge CandidateBarrier;
	CandidateBarrier.OutputPin = CandidateBarrierSource->GetOutputPin();
	CandidateBarrier.InputPin = CandidateBarrierDestination->GetInputPin();
	CandidateBarrier.OutputAnchor = FVector2D(200.0, 0.0);
	CandidateBarrier.InputAnchor = FVector2D(300.0, 0.0);
	CandidateBarrier.StableKey = TEXT("Z.CandidateBarrier");
	CandidateBarrier.bExecution = true;
	CandidateBarrier.bReservationOnly = true;
	const TArray<FRerouteEdge> Edges = { Target, BaselineBarrier, CandidateBarrier };
	const TSet<UEdGraphNode*> Scope = { Fixture.Source, Fixture.Destination };
	FRerouteSettings Settings;
	Settings.MaxKnotsPerWire = 2;
	const FRerouteResult Result =
		FK2RerouteRouter::Route(*Fixture.Graph, Edges, TConstArrayView<FRerouteObstacle>(), Scope, Settings, 16.0);

	TestFalse(TEXT("equal crossing counts cannot hide a new crossing identity"), Result.WasModified());
	TestEqual(TEXT("the crossing-substitution route is reported as skipped"), Result.SkippedWires, 1);
	TestTrue(TEXT("the original target remains direct"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestTrue(TEXT("the baseline barrier remains direct"), HasDirectLink(*BaselineBarrierSource, *BaselineBarrierDestination));
	TestTrue(
		TEXT("the candidate barrier remains direct"), HasDirectLink(*CandidateBarrierSource, *CandidateBarrierDestination)
	);
	return true;
}

enum class EBarrierAbove : uint8
{
	Absent,
	Present
};

enum class EBarrierBelow : uint8
{
	Absent,
	Present
};

struct FHiddenWireFixture
{
	TArray<FRerouteEdge> Edges;
	TArray<FRerouteObstacle> Obstacles;
	TSet<UEdGraphNode*> Scope;
	FRerouteEdge Target;
	TArray<FRerouteEdge> Barriers;
};

FHiddenWireFixture MakeHiddenWireFixture(const EBarrierAbove BarrierAbove, const EBarrierBelow BarrierBelow)
{
	FHiddenWireFixture Fixture;
	UEdGraph* Graph = MakeGraph();
	UK2Node_Knot* Source = AddKnot(*Graph, FVector2D(0.0, 0.0));
	UK2Node_Knot* Destination = AddKnot(*Graph, FVector2D(600.0, 0.0));
	Connect(*Graph, *Source, *Destination);
	Fixture.Target.OutputPin = Source->GetOutputPin();
	Fixture.Target.InputPin = Destination->GetInputPin();
	Fixture.Target.OutputAnchor = FVector2D(0.0, 0.0);
	Fixture.Target.InputAnchor = FVector2D(600.0, 0.0);
	Fixture.Target.StableKey = TEXT("A.HiddenTarget");
	Fixture.Edges.Add(Fixture.Target);
	Fixture.Scope = { Source, Destination };
	Fixture.Obstacles.Add({ nullptr, FBox2D(FVector2D(250.0, -40.0), FVector2D(350.0, 40.0)) });

	const auto AddBarrier = [&Fixture, Graph](const FVector2D Start, const FVector2D End, const TCHAR* Key)
	{
		UK2Node_Knot* BarrierSource = AddKnot(*Graph, Start);
		UK2Node_Knot* BarrierDestination = AddKnot(*Graph, End);
		Connect(*Graph, *BarrierSource, *BarrierDestination);
		FRerouteEdge Barrier;
		Barrier.OutputPin = BarrierSource->GetOutputPin();
		Barrier.InputPin = BarrierDestination->GetInputPin();
		Barrier.OutputAnchor = Start;
		Barrier.InputAnchor = End;
		Barrier.StableKey = Key;
		Barrier.bExecution = true;
		Barrier.bReservationOnly = true;
		Fixture.Edges.Add(Barrier);
		Fixture.Barriers.Add(Barrier);
	};
	if (BarrierAbove == EBarrierAbove::Present)
	{
		AddBarrier(FVector2D(300.0, -1000.0), FVector2D(300.0, -100.0), TEXT("Z.BarrierAbove"));
	}
	if (BarrierBelow == EBarrierBelow::Present)
	{
		AddBarrier(FVector2D(300.0, 100.0), FVector2D(300.0, 1000.0), TEXT("Z.BarrierBelow"));
	}
	return Fixture;
}

int32 CountPlannedBarrierCrossings(const FHiddenWireFixture& Fixture, const FPlannedReroute& Route)
{
	TArray<FVector2D> Polyline{ Fixture.Target.OutputAnchor };
	Polyline.Append(Route.Waypoints);
	Polyline.Add(Fixture.Target.InputAnchor);
	int32 Crossings = 0;
	for (const FRerouteEdge& Barrier : Fixture.Barriers)
	{
		Crossings += CountProperPolylineCrossings(Polyline, Barrier.OutputAnchor, Barrier.InputAnchor);
	}
	return Crossings;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteHiddenWireAcceptsCrossingTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.SoftCrossings.HiddenWireTakesRouteWithOneCrossing",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteHiddenWireAcceptsCrossingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FHiddenWireFixture Fixture = MakeHiddenWireFixture(EBarrierAbove::Present, EBarrierBelow::Present);
	const FReroutePlan Plan =
		FK2RerouteRouter::Plan(Fixture.Edges, Fixture.Obstacles, Fixture.Scope, FRerouteSettings(), 16.0);

	TestFalse(TEXT("planning stays within its work budget"), Plan.bPlanningBudgetExhausted);
	TestEqual(
		TEXT("given a wire under a node when every detour crosses a wire then it is still routed"), Plan.Routes.Num(), 1
	);
	if (Plan.Routes.Num() != 1) { return false; }
	TestEqual(TEXT("then the route adds exactly one crossing"), CountPlannedBarrierCrossings(Fixture, Plan.Routes[0]), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteHiddenWirePrefersNoCrossingTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.SoftCrossings.HiddenWirePrefersDetourWithoutCrossing",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteHiddenWirePrefersNoCrossingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FHiddenWireFixture Fixture = MakeHiddenWireFixture(EBarrierAbove::Present, EBarrierBelow::Absent);
	const FReroutePlan Plan =
		FK2RerouteRouter::Plan(Fixture.Edges, Fixture.Obstacles, Fixture.Scope, FRerouteSettings(), 16.0);

	TestEqual(TEXT("given a wire under a node with a clear detour below then it is routed"), Plan.Routes.Num(), 1);
	if (Plan.Routes.Num() != 1) { return false; }
	TestEqual(TEXT("then the detour without a crossing wins"), CountPlannedBarrierCrossings(Fixture, Plan.Routes[0]), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteManualKnotJunctionTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.ManualKnotInputAndOutputShareOnePhysicalTerminal",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteManualKnotJunctionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UEdGraph* Graph = MakeGraph();
	UK2Node_Knot* Source = AddKnot(*Graph, FVector2D(0.0, 100.0));
	UK2Node_Knot* Junction = AddKnot(*Graph, FVector2D(200.0, 100.0));
	UK2Node_Knot* Destination = AddKnot(*Graph, FVector2D(400.0, 100.0));
	Connect(*Graph, *Source, *Junction);
	Connect(*Graph, *Junction, *Destination);

	FRerouteEdge First;
	First.OutputPin = Source->GetOutputPin();
	First.InputPin = Junction->GetInputPin();
	First.OutputAnchor = FVector2D(0.0, 100.0);
	First.InputAnchor = FVector2D(200.0, 100.0);
	First.StableKey = TEXT("ManualJunction.First");
	First.bExecution = true;
	FRerouteEdge Second;
	Second.OutputPin = Junction->GetOutputPin();
	Second.InputPin = Destination->GetInputPin();
	Second.OutputAnchor = FVector2D(200.0, 100.0);
	Second.InputAnchor = FVector2D(400.0, 100.0);
	Second.StableKey = TEXT("ManualJunction.Second");
	Second.bExecution = true;
	const TArray<FRerouteEdge> Edges = { First, Second };
	const TSet<UEdGraphNode*> Scope = { Source, Junction, Destination };
	const FRerouteSettings Settings;
	const FRerouteResult Result =
		FK2RerouteRouter::Route(*Graph, Edges, TConstArrayView<FRerouteObstacle>(), Scope, Settings, 16.0);

	TestFalse(TEXT("adjacent manual-knot segments do not trigger a false crossing route"), Result.WasModified());
	TestEqual(TEXT("adjacent manual-knot segments are not skipped"), Result.SkippedWires, 0);
	TestTrue(TEXT("the first manual segment remains direct"), HasDirectLink(*Source, *Junction));
	TestTrue(TEXT("the second manual segment remains direct"), HasDirectLink(*Junction, *Destination));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteMultiLinkManualKnotPreservationTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.MultiLinkManualKnotTangentIsPreserved",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteMultiLinkManualKnotPreservationTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	UK2Node_Knot* Incoming = AddKnot(*Fixture.Graph, FVector2D(600.0, 100.0));
	TestTrue(
		TEXT("the source knot receives its authored second connection"), Connect(*Fixture.Graph, *Incoming, *Fixture.Source)
	);
	const FRerouteEdge Edge = MakeEdge(Fixture, TEXT("ManualKnot.MultiLinkEndpoint"));
	const FRerouteResult Result = RouteEdge(Fixture, Edge);

	TestFalse(TEXT("a multi-link manual endpoint is not rewritten from stale tangent averages"), Result.WasModified());
	TestEqual(TEXT("the ambiguous manual-knot route is reported as skipped"), Result.SkippedWires, 1);
	TestTrue(TEXT("the authored backward segment remains direct"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestTrue(TEXT("the authored incoming segment remains direct"), HasDirectLink(*Incoming, *Fixture.Source));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteReversedManualKnotHintSideTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.ReversedManualKnotRejectsOppositeSideHint",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteReversedManualKnotHintSideTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	FRerouteEdge Edge = MakeEdge(Fixture, TEXT("ManualKnot.ReversedHintSide"));
	Edge.Tangents.Output = EKnotTangent::Reversed;
	Edge.Tangents.Input = EKnotTangent::Reversed;
	Edge.PreferredWaypoints = {
		FVector2D(448.0, 100.0),
		FVector2D(448.0, 0.0),
		FVector2D(48.0, 0.0),
		FVector2D(48.0, 100.0),
	};
	const FRerouteResult Result = RouteEdge(Fixture, Edge);
	const TArray<UK2Node_Knot*> Knots = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, Edge.StableKey);

	TestEqual(TEXT("the backward wire still receives a safe generated route"), Result.RoutedWires, 1);
	if (Knots.Num() >= 2)
	{
		TestTrue(
			TEXT("the chosen source stub retains the reversed left side"),
			GetKnotCenter(*Knots[0]).X < Edge.OutputAnchor.X
		);
		TestTrue(
			TEXT("the chosen destination stub retains the reversed right side"),
			GetKnotCenter(*Knots.Last()).X > Edge.InputAnchor.X
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteReversedManualKnotObstacleTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.ReversedManualKnotEndpointCorridors",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteReversedManualKnotObstacleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	FRerouteEdge Edge = MakeEdge(Fixture, TEXT("ManualKnot.ReversedEndpoints"));
	Edge.Tangents.Output = EKnotTangent::Reversed;
	Edge.Tangents.Input = EKnotTangent::Reversed;
	Edge.PreferredWaypoints = {
		FVector2D(352.0, 100.0),
		FVector2D(352.0, 0.0),
		FVector2D(144.0, 0.0),
		FVector2D(144.0, 100.0),
	};
	const TArray<FRerouteObstacle> Obstacles = {
		FRerouteObstacle{ Fixture.Source,      FBox2D(FVector2D(379.0, 88.0), FVector2D(421.0, 112.0)) },
		FRerouteObstacle{ Fixture.Destination, FBox2D(FVector2D(79.0,  88.0), FVector2D(121.0, 112.0)) },
	};
	FRerouteSettings Settings;
	Settings.ObstacleClearance = 0.0;
	const FRerouteResult Result = RouteEdge(Fixture, Edge, Obstacles, Settings);
	const TArray<UK2Node_Knot*> Knots = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, Edge.StableKey);

	TestEqual(TEXT("the reversed manual-knot wire installs one safe route"), Result.RoutedWires, 1);
	TestEqual(TEXT("the reversed endpoint corridors do not reject the route"), Result.SkippedWires, 0);
	TestFalse(
		TEXT("the routed wire replaces the backward direct link"), HasDirectLink(*Fixture.Source, *Fixture.Destination)
	);
	if (Knots.Num() >= 2)
	{
		TestTrue(
			TEXT("the source stub exits through the reversed left side"), GetKnotCenter(*Knots[0]).X < Edge.OutputAnchor.X
		);
		TestTrue(
			TEXT("the destination stub enters through the reversed right side"),
			GetKnotCenter(*Knots.Last()).X > Edge.InputAnchor.X
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSnappedLinkTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.SnappedLinkKeepsItsDirectWire",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSnappedLinkTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRouteFixture Fixture = MakeBackwardFixture();
	Fixture.Source->GetOutputPin()->SetSnappedChild(Fixture.Destination->GetInputPin());
	TestTrue(TEXT("precondition: the backward link is snapped"), Fixture.Destination->GetInputPin()->IsSnapped());
	const int32 OriginalNodeCount = Fixture.Graph->Nodes.Num();
	const FRerouteResult Result = RouteEdge(Fixture, MakeEdge(Fixture, TEXT("Snapped.Backward")));

	TestEqual(TEXT("a snapped link is not routed"), Result.RoutedWires, 0);
	TestEqual(TEXT("no reroute node is added"), Fixture.Graph->Nodes.Num(), OriginalNodeCount);
	TestTrue(TEXT("the direct link stays"), HasDirectLink(*Fixture.Source, *Fixture.Destination));
	TestTrue(TEXT("the snap stays"), Fixture.Destination->GetInputPin()->IsSnapped());
	return true;
}

namespace
{
struct FClassDefaultsFixture
{
	TStrongObjectPtr<UBlueprint> Blueprint;
	UEdGraph* Graph = nullptr;
	UK2Node_Knot* ClassSource = nullptr;
	UK2Node_GetClassDefaults* Defaults = nullptr;
	UEdGraphPin* ClassPin = nullptr;
};

FClassDefaultsFixture MakeClassDefaultsFixture()
{
	FClassDefaultsFixture Fixture;
	UPackage* Package = CreatePackage(
		*FString::Printf(TEXT("/Temp/GraphFormatterRoutingTests/D_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits))
	);
	Package->SetFlags(RF_Transient);
	Fixture.Blueprint.Reset(
		FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			Package,
			TEXT("BP_RouteClassDefaults"),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass()
		)
	);
	Fixture.Graph = Fixture.Blueprint->UbergraphPages[0];
	Fixture.ClassSource = AddKnot(*Fixture.Graph, FVector2D(400.0, 100.0));
	FEdGraphPinType ClassType;
	ClassType.PinCategory = UEdGraphSchema_K2::PC_Class;
	ClassType.PinSubCategoryObject = APawn::StaticClass();
	Fixture.ClassSource->GetInputPin()->PinType = ClassType;
	Fixture.ClassSource->GetOutputPin()->PinType = ClassType;

	FGraphNodeCreator<UK2Node_GetClassDefaults> NodeCreator(*Fixture.Graph);
	Fixture.Defaults = NodeCreator.CreateNode(false);
	Fixture.Defaults->NodePosX = 100;
	Fixture.Defaults->NodePosY = 100;
	NodeCreator.Finalize();
	Fixture.ClassPin = Fixture.Defaults->FindPin(TEXT("Class"), EGPD_Input);
	if (Fixture.ClassPin != nullptr)
	{
		Fixture.ClassSource->GetOutputPin()->MakeLinkTo(Fixture.ClassPin);
		Fixture.Defaults->PinConnectionListChanged(Fixture.ClassPin);
	}
	return Fixture;
}

TOptional<FName> ExposeFirstHiddenPin(UK2Node_GetClassDefaults& Defaults)
{
	const FArrayProperty* Property =
		FindFProperty<FArrayProperty>(UK2Node_GetClassDefaults::StaticClass(), TEXT("ShowPinForProperties"));
	if (Property == nullptr) { return {}; }
	for (FOptionalPinFromProperty& Record : *Property->ContainerPtrToValuePtr<TArray<FOptionalPinFromProperty>>(&Defaults))
	{
		if (Record.bShowPin || !Record.bCanToggleVisibility) { continue; }
		Record.bShowPin = true;
		const FName Exposed = Record.PropertyName;
		Defaults.ReconstructNode();
		return Exposed;
	}
	return {};
}

FString DescribeOutputPins(const UEdGraphNode& Node)
{
	TArray<FString> Parts;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin->Direction != EGPD_Output) { continue; }
		Parts.Add(FString::Printf(TEXT("%s=%s"), *Pin->PinName.ToString(), *Pin->PinId.ToString()));
	}
	return FString::Join(Parts, TEXT(","));
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteClassDefaultsTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.RouteIntoGetClassDefaultsKeepsExposedPins",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteClassDefaultsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FClassDefaultsFixture Fixture = MakeClassDefaultsFixture();
	if (!TestNotNull(TEXT("precondition: the Class pin exists"), Fixture.ClassPin)) { return false; }
	const TOptional<FName> Exposed = ExposeFirstHiddenPin(*Fixture.Defaults);
	if (!TestTrue(TEXT("precondition: a parent-class pin can be exposed"), Exposed.IsSet())) { return false; }
	TestNotNull(TEXT("precondition: the exposed pin exists"), Fixture.Defaults->FindPin(*Exposed, EGPD_Output));
	const FString PinsBefore = DescribeOutputPins(*Fixture.Defaults);

	FRerouteEdge Edge;
	Edge.OutputPin = Fixture.ClassSource->GetOutputPin();
	Edge.InputPin = Fixture.Defaults->FindPin(TEXT("Class"), EGPD_Input);
	Edge.OutputAnchor = FVector2D(442.0, 112.0);
	Edge.InputAnchor = FVector2D(100.0, 140.0);
	Edge.StableKey = TEXT("ClassDefaults.Backward");
	const TSet<UEdGraphNode*> Scope = { Fixture.ClassSource, Fixture.Defaults };
	const FRerouteResult Result = FK2RerouteRouter::Route(
		*Fixture.Graph, MakeArrayView(&Edge, 1), TConstArrayView<FRerouteObstacle>(), Scope, FRerouteSettings(), 16.0
	);

	TestEqual(TEXT("precondition: the backward class wire is routed"), Result.RoutedWires, 1);
	TestNotNull(TEXT("the exposed pin survives routing"), Fixture.Defaults->FindPin(*Exposed, EGPD_Output));
	TestEqual(TEXT("output pin names and ids are unchanged"), DescribeOutputPins(*Fixture.Defaults), PinsBefore);
	return true;
}

namespace
{
constexpr double PolylinePointTolerance = 1.0e-6;
constexpr int32 MaxLoggedFailures = 8;
constexpr TCHAR ShapeEdgeKey[] = TEXT("Shape.ForwardUnderNode");
constexpr TCHAR TapTrunkKey[] = TEXT("Tap.Trunk");
constexpr TCHAR TapBranchKey[] = TEXT("Tap.Branch");
constexpr int32 TappedTrunkKnot = 1;

// WHY: the UGraphEditorSettings constructor values; no engine or project ini overrides them.
struct FSplineTangentPreferences
{
	float ForwardHorizontalRange = 1000.0f;
	float ForwardVerticalRange = 1000.0f;
	FVector2f ForwardFromHorizontal{ 1.0f, 0.0f };
	FVector2f ForwardFromVertical{ 1.0f, 0.0f };
	float BackwardHorizontalRange = 200.0f;
	float BackwardVerticalRange = 200.0f;
	FVector2f BackwardFromHorizontal{ 2.0f, 0.0f };
	FVector2f BackwardFromVertical{ 1.5f, 0.0f };
};

[[nodiscard]]
FSplineTangentPreferences AlteredSplinePreferences()
{
	FSplineTangentPreferences Preferences;
	Preferences.ForwardHorizontalRange = 50.0f;
	Preferences.ForwardVerticalRange = 2000.0f;
	Preferences.ForwardFromHorizontal = FVector2f(3.0f, 0.0f);
	Preferences.ForwardFromVertical = FVector2f(0.25f, 0.0f);
	Preferences.BackwardHorizontalRange = 2000.0f;
	Preferences.BackwardVerticalRange = 10.0f;
	Preferences.BackwardFromHorizontal = FVector2f(0.5f, 0.0f);
	Preferences.BackwardFromVertical = FVector2f(4.0f, 0.0f);
	return Preferences;
}

[[nodiscard]]
FSplineTangentPreferences ReadSplinePreferences(const UGraphEditorSettings& Settings)
{
	FSplineTangentPreferences Preferences;
	Preferences.ForwardHorizontalRange = Settings.ForwardSplineHorizontalDeltaRange;
	Preferences.ForwardVerticalRange = Settings.ForwardSplineVerticalDeltaRange;
	Preferences.ForwardFromHorizontal = Settings.ForwardSplineTangentFromHorizontalDelta;
	Preferences.ForwardFromVertical = Settings.ForwardSplineTangentFromVerticalDelta;
	Preferences.BackwardHorizontalRange = Settings.BackwardSplineHorizontalDeltaRange;
	Preferences.BackwardVerticalRange = Settings.BackwardSplineVerticalDeltaRange;
	Preferences.BackwardFromHorizontal = Settings.BackwardSplineTangentFromHorizontalDelta;
	Preferences.BackwardFromVertical = Settings.BackwardSplineTangentFromVerticalDelta;
	return Preferences;
}

void WriteSplinePreferences(UGraphEditorSettings& Settings, const FSplineTangentPreferences& Preferences)
{
	Settings.ForwardSplineHorizontalDeltaRange = Preferences.ForwardHorizontalRange;
	Settings.ForwardSplineVerticalDeltaRange = Preferences.ForwardVerticalRange;
	Settings.ForwardSplineTangentFromHorizontalDelta = Preferences.ForwardFromHorizontal;
	Settings.ForwardSplineTangentFromVerticalDelta = Preferences.ForwardFromVertical;
	Settings.BackwardSplineHorizontalDeltaRange = Preferences.BackwardHorizontalRange;
	Settings.BackwardSplineVerticalDeltaRange = Preferences.BackwardVerticalRange;
	Settings.BackwardSplineTangentFromHorizontalDelta = Preferences.BackwardFromHorizontal;
	Settings.BackwardSplineTangentFromVerticalDelta = Preferences.BackwardFromVertical;
}

class FScopedSplinePreferences
{
public:
	explicit FScopedSplinePreferences(const FSplineTangentPreferences& Preferences)
		: Saved(ReadSplinePreferences(*GetDefault<UGraphEditorSettings>()))
	{ Apply(Preferences); }

	~FScopedSplinePreferences() { Apply(Saved); }

	FScopedSplinePreferences(const FScopedSplinePreferences&) = delete;
	FScopedSplinePreferences& operator=(const FScopedSplinePreferences&) = delete;

	void Apply(const FSplineTangentPreferences& Preferences) const
	{ WriteSplinePreferences(*GetMutableDefault<UGraphEditorSettings>(), Preferences); }

private:
	FSplineTangentPreferences Saved;
};

[[nodiscard]]
int32 IndexOfPointNear(const TArray<FVector2D>& Points, const FVector2D& Expected)
{
	return Points.IndexOfByPredicate([&Expected](const FVector2D& Point)
									 { return Point.Equals(Expected, PolylinePointTolerance); });
}

[[nodiscard]]
FString DescribePoints(const TArray<FVector2D>& Points)
{
	TArray<FString> Parts;
	for (const FVector2D& Point : Points)
	{
		Parts.Add(FString::Printf(TEXT("(%.6f,%.6f)"), Point.X, Point.Y));
	}
	return FString::Join(Parts, TEXT(" "));
}

[[nodiscard]]
FString DescribeFirstDifference(const TArray<FVector2D>& Expected, const TArray<FVector2D>& Actual)
{
	const int32 Shared = FMath::Min(Expected.Num(), Actual.Num());
	int32 Index = 0;
	while (Index < Shared && Expected[Index] == Actual[Index])
	{
		++Index;
	}
	const FString ExpectedPoint = Expected.IsValidIndex(Index) ? Expected[Index].ToString() : FString(TEXT("none"));
	const FString ActualPoint = Actual.IsValidIndex(Index) ? Actual[Index].ToString() : FString(TEXT("none"));
	return FString::Printf(
		TEXT("%d vs %d points, first difference at %d: %s vs %s"), Expected.Num(), Actual.Num(), Index, *ExpectedPoint, *ActualPoint
	);
}

UEdGraphPin* AddPlainPin(UEdGraph& Graph, const FVector2D Position, const EEdGraphPinDirection Direction, const FName Category)
{
	UK2Node_DeadClass* Node = AddPlainK2Node(Graph, Position);
	return Node->CreatePin(Direction, Category, Direction == EGPD_Output ? FName(TEXT("Out")) : FName(TEXT("In")));
}

struct FFanOutPins
{
	UEdGraph* Graph = nullptr;
	UEdGraphPin* Source = nullptr;
	UEdGraphPin* Routed = nullptr;
	UEdGraphPin* Sibling = nullptr;
};

[[nodiscard]]
FFanOutPins MakeFanOutPins()
{
	FFanOutPins Pins;
	Pins.Graph = MakeGraph();
	Pins.Source = AddPlainPin(*Pins.Graph, FVector2D(400.0, 100.0), EGPD_Output, UEdGraphSchema_K2::PC_Int);
	Pins.Routed = AddPlainPin(*Pins.Graph, FVector2D(100.0, 100.0), EGPD_Input, UEdGraphSchema_K2::PC_Int);
	Pins.Sibling = AddPlainPin(*Pins.Graph, FVector2D(100.0, 300.0), EGPD_Input, UEdGraphSchema_K2::PC_Int);
	Pins.Source->MakeLinkTo(Pins.Routed, false);
	Pins.Source->MakeLinkTo(Pins.Sibling, false);
	return Pins;
}

[[nodiscard]]
FPlannedReroute MakePlannedRoute(UEdGraphPin& Output, UEdGraphPin& Input, const FString& StableKey, TArray<FVector2D> Waypoints)
{
	FPlannedReroute Route;
	Route.Edge.OutputPin = &Output;
	Route.Edge.InputPin = &Input;
	Route.Edge.StableKey = StableKey;
	Route.Waypoints = MoveTemp(Waypoints);
	Route.OutputNode = Output.GetOwningNode();
	Route.InputNode = Input.GetOwningNode();
	Route.OutputPinId = Output.PinId;
	Route.InputPinId = Input.PinId;
	return Route;
}

[[nodiscard]]
TArray<FVector2D> BackwardDetour()
{ return { FVector2D(464.0, 100.0), FVector2D(464.0, 200.0), FVector2D(48.0, 200.0), FVector2D(48.0, 100.0) }; }

void AppendTerminalsThrough(const UEdGraphPin& From, TSet<const UEdGraphNode*>& VisitedKnots, TArray<const UEdGraphPin*>& OutTerminals)
{
	for (const UEdGraphPin* Linked : From.LinkedTo)
	{
		if (Linked == nullptr) { continue; }
		const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Linked->GetOwningNode());
		if (Knot == nullptr)
		{
			OutTerminals.Add(Linked);
			continue;
		}
		if (VisitedKnots.Contains(Knot)) { continue; }
		VisitedKnots.Add(Knot);
		AppendTerminalsThrough(*Knot->GetOutputPin(), VisitedKnots, OutTerminals);
	}
}

void AppendLogicalLinkNames(const UEdGraphPin& Output, TArray<FString>& Names)
{
	TSet<const UEdGraphNode*> VisitedKnots;
	TArray<const UEdGraphPin*> Terminals;
	AppendTerminalsThrough(Output, VisitedKnots, Terminals);
	for (const UEdGraphPin* Terminal : Terminals)
	{
		Names.Add(
			FString::Printf(
				TEXT("%s.%s->%s.%s"),
				*Output.GetOwningNode()->GetName(),
				*Output.PinName.ToString(),
				*Terminal->GetOwningNode()->GetName(),
				*Terminal->PinName.ToString()
			)
		);
	}
}

[[nodiscard]]
TArray<FString> LogicalLinkNames(const UEdGraph& Graph)
{
	TArray<FString> Names;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (Node == nullptr || Node->IsA<UK2Node_Knot>()) { continue; }
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin != nullptr && Pin->Direction == EGPD_Output) { AppendLogicalLinkNames(*Pin, Names); }
		}
	}
	Names.Sort();
	return Names;
}

[[nodiscard]]
TSet<UEdGraphNode*> AllNodesOf(const UEdGraph& Graph)
{
	TSet<UEdGraphNode*> Nodes;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (Node != nullptr) { Nodes.Add(Node.Get()); }
	}
	return Nodes;
}

void StripGeneratedMarkers(const UEdGraph& Graph)
{
	for (const UK2Node_Knot* Knot : GetGeneratedKnots(Graph))
	{
		Knot->GetOutermost()->GetMetaData().RemoveValue(Knot, GeneratedRerouteMetadataKey);
	}
}

[[nodiscard]]
FReroutePlan PlanWithShape(
	const FRouteFixture& Fixture, const FRerouteEdge& Edge, const FRerouteObstacle& Obstacle, const EWireCheckShape Shape
)
{
	FRerouteSettings Settings;
	Settings.ObstacleClearance = 0.0;
	Settings.WireCheckShape = Shape;
	const TSet<UEdGraphNode*> Scope = { Fixture.Source, Fixture.Destination };
	return FK2RerouteRouter::Plan(MakeArrayView(&Edge, 1), MakeArrayView(&Obstacle, 1), Scope, Settings, 16.0);
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteCheckPolylineShapeTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.WireCheckShape.CheckPolylineTakesExplicitShape",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteCheckPolylineShapeTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const TArray<FVector2D> Logical = { FVector2D(0.0, 0.0), FVector2D(400.0, 200.0) };
	const TArray<FVector2D> FirstStraight = FK2RerouteRouter::BuildCheckPolyline(Logical, EWireCheckShape::Straight);
	const TArray<FVector2D> Spline = FK2RerouteRouter::BuildCheckPolyline(Logical, EWireCheckShape::Spline);
	const TArray<FVector2D> SecondStraight = FK2RerouteRouter::BuildCheckPolyline(Logical, EWireCheckShape::Straight);
	TestTrue(
		FString::Printf(TEXT("a straight check keeps the logical points, got %s"), *DescribePoints(FirstStraight)),
		FirstStraight == Logical
	);
	TestTrue(TEXT("a spline check is the drawn spline"), Spline == FK2RerouteRouter::BuildRenderedPolyline(Logical));
	TestTrue(TEXT("a straight check after a spline check keeps the logical points"), SecondStraight == Logical);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ReroutePlanShapeSettingsTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.WireCheckShape.PlanShapeComesFromSettings",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ReroutePlanShapeSettingsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FScopedSplinePreferences Defaults(FSplineTangentPreferences{});
	FRouteFixture Fixture = MakeBackwardFixture();
	const FRerouteEdge Edge = MakeEdge(Fixture, ShapeEdgeKey, FVector2D(0.0, 0.0), FVector2D(400.0, 200.0));
	const FRerouteObstacle Obstacle{ nullptr, FBox2D(FVector2D(108.0, 20.0), FVector2D(130.0, 42.0)) };
	const TArray<FVector2D> Drawn =
		FK2RerouteRouter::BuildRenderedPolyline(TArray<FVector2D>{ Edge.OutputAnchor, Edge.InputAnchor });
	TestTrue(
		TEXT("precondition: the drawn curve passes inside the node"),
		Drawn.ContainsByPredicate([&Obstacle](const FVector2D& Point) { return Obstacle.Bounds.IsInside(Point); })
	);
	TestEqual(
		TEXT("precondition: the straight wire misses the node"),
		FK2RerouteRouter::SegmentTouchesClosedBox(Edge.OutputAnchor, Edge.InputAnchor, Obstacle.Bounds.ExpandBy(1.0)),
		ESegmentBoxContact::Apart
	);
	const FReroutePlan FirstStraight = PlanWithShape(Fixture, Edge, Obstacle, EWireCheckShape::Straight);
	const FReroutePlan Spline = PlanWithShape(Fixture, Edge, Obstacle, EWireCheckShape::Spline);
	const FReroutePlan SecondStraight = PlanWithShape(Fixture, Edge, Obstacle, EWireCheckShape::Straight);
	TestTrue(TEXT("a straight check needs no route"), FirstStraight.RequiredRouteKeys.IsEmpty());
	TestTrue(TEXT("a spline check needs a route"), Spline.RequiredRouteKeys.Contains(Edge.StableKey));
	TestTrue(TEXT("a straight check after a spline check still needs no route"), SecondStraight.RequiredRouteKeys.IsEmpty());
	return true;
}

namespace
{
struct FSplineCase
{
	const TCHAR* Name = nullptr;
	TArray<FVector2D> Points;
	FWireEndTangents Tangents;
};

[[nodiscard]]
TArray<FSplineCase> SplineCases()
{
	FWireEndTangents Reversed;
	Reversed.Output = EKnotTangent::Reversed;
	Reversed.Input = EKnotTangent::Reversed;
	return {
		{ TEXT("a forward wire"),                { FVector2D(0.0, 0.0), FVector2D(400.0, 200.0) },                         {}       },
		{ TEXT("a long forward wire"),           { FVector2D(0.0, 0.0), FVector2D(1600.0, 400.0) },                        {}       },
		{ TEXT("a backward wire"),               { FVector2D(400.0, 0.0), FVector2D(0.0, 200.0) },                         {}       },
		{ TEXT("a chain with a reversed knot"),  { FVector2D(0.0, 0.0), FVector2D(300.0, 0.0), FVector2D(-100.0, 200.0) }, {}       },
		{ TEXT("a wire between reversed knots"), { FVector2D(0.0, 0.0), FVector2D(400.0, 200.0) },                         Reversed },
	};
}

struct FSplineSample
{
	const TCHAR* Name = nullptr;
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
	FVector2D Expected = FVector2D::ZeroVector;
};
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSplinePreferencesTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.SplineTangents.ResultIgnoresEditorPreferences",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSplinePreferencesTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const TArray<FSplineCase> Cases = SplineCases();
	const FScopedSplinePreferences Preferences(FSplineTangentPreferences{});
	TArray<TArray<FVector2D>> WithDefaults;
	for (const FSplineCase& Case : Cases)
	{
		WithDefaults.Add(FK2RerouteRouter::BuildRenderedPolyline(Case.Points, Case.Tangents));
	}
	Preferences.Apply(AlteredSplinePreferences());
	for (int32 Index = 0; Index < Cases.Num(); ++Index)
	{
		const TArray<FVector2D> WithAltered =
			FK2RerouteRouter::BuildRenderedPolyline(Cases[Index].Points, Cases[Index].Tangents);
		TestTrue(
			FString::Printf(
				TEXT("%s is drawn the same with other editor spline preferences: %s"),
				Cases[Index].Name,
				*DescribeFirstDifference(WithDefaults[Index], WithAltered)
			),
			WithAltered == WithDefaults[Index]
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSplineDefaultsTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.SplineTangents.UnrealDefaultTangentsAreUsed",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSplineDefaultsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FScopedSplinePreferences Defaults(FSplineTangentPreferences{});
	const FSplineSample Samples[] = {
		{ TEXT("forward, t = 0.25"),                         FVector2D(0.0, 0.0), FVector2D(400.0, 200.0), FVector2D(118.75, 31.25)  },
		{ TEXT("forward, t = 0.5"),                          FVector2D(0.0, 0.0), FVector2D(400.0, 200.0), FVector2D(200.0,  100.0)  },
		{ TEXT("forward, t = 0.75"),                         FVector2D(0.0, 0.0), FVector2D(400.0, 200.0), FVector2D(281.25, 168.75) },
		{ TEXT("forward with a clamped tangent, t = 0.25"),
         FVector2D(0.0,													 0.0),
         FVector2D(1600.0,																		 400.0),
         FVector2D(381.25,																								   62.5)   },
		{ TEXT("forward with a clamped tangent, t = 0.75"),
         FVector2D(0.0,													 0.0),
         FVector2D(1600.0,																		 400.0),
         FVector2D(1218.75,																								  337.5)  },
		{ TEXT("backward with a clamped tangent, t = 0.25"),
         FVector2D(400.0,												   0.0),
         FVector2D(0.0,																			200.0),
         FVector2D(403.125,																								  31.25)  },
		{ TEXT("backward with a clamped tangent, t = 0.5"),
         FVector2D(400.0,												   0.0),
         FVector2D(0.0,																			200.0),
         FVector2D(200.0,																									100.0)  },
	};
	for (const FSplineSample& Sample : Samples)
	{
		const TArray<FVector2D> Drawn =
			FK2RerouteRouter::BuildRenderedPolyline(TArray<FVector2D>{ Sample.Start, Sample.End });
		if (IndexOfPointNear(Drawn, Sample.Expected) != INDEX_NONE) { continue; }
		AddError(
			FString::Printf(
				TEXT("%s: %s is not on the drawn spline %s"), Sample.Name, *Sample.Expected.ToString(), *DescribePoints(Drawn)
			)
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteFanOutLogicalLinksTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.LogicalLinks.FanOutRouteKeepsSiblingLinks",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteFanOutLogicalLinksTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FFanOutPins Pins = MakeFanOutPins();
	const TArray<FString> Before = LogicalLinkNames(*Pins.Graph);
	TestEqual(TEXT("precondition: the source has two logical links"), Before.Num(), 2);
	FReroutePlan Plan;
	Plan.Routes.Add(MakePlannedRoute(*Pins.Source, *Pins.Routed, TEXT("FanOut.Routed"), BackwardDetour()));
	const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Pins.Graph, Plan);
	const TArray<FString> After = LogicalLinkNames(*Pins.Graph);

	TestEqual(TEXT("the branch is routed"), Result.RoutedWires, 1);
	TestFalse(TEXT("routing keeps topology safety"), Result.HasFatalError());
	TestTrue(FString::Printf(TEXT("every logical link is kept: %s"), *FString::Join(After, TEXT(", "))), After == Before);
	TestTrue(TEXT("the sibling stays a direct link"), Pins.Source->LinkedTo.Contains(Pins.Sibling));
	TestEqual(TEXT("the sibling keeps exactly its source"), Pins.Sibling->LinkedTo.Num(), 1);
	TestFalse(TEXT("the routed branch is no longer direct"), Pins.Source->LinkedTo.Contains(Pins.Routed));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSiblingSwapTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.LogicalLinks.FanOutSiblingSwapIsDetected",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSiblingSwapTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FFanOutPins Pins = MakeFanOutPins();
	UEdGraphPin* Replacement = AddPlainPin(*Pins.Graph, FVector2D(100.0, 500.0), EGPD_Input, UEdGraphSchema_K2::PC_Int);
	const TArray<const UEdGraphPin*> Affected = { Pins.Source, Pins.Routed };
	const TArray<FLogicalLink> Before = FK2RerouteRouter::CollectLogicalLinks(Affected);
	TestEqual(TEXT("the source and the routed input see three logical links"), Before.Num(), 3);

	FReroutePlan Plan;
	Plan.Routes.Add(MakePlannedRoute(*Pins.Source, *Pins.Routed, TEXT("Swap.Routed"), BackwardDetour()));
	TestEqual(TEXT("precondition: the branch is routed"), FK2RerouteRouter::ApplyPlan(*Pins.Graph, Plan).RoutedWires, 1);
	const ELogicalLinkChange AfterRoute =
		FK2RerouteRouter::CompareLogicalLinks(Before, FK2RerouteRouter::CollectLogicalLinks(Affected));
	TestEqual(TEXT("routing keeps every logical link"), AfterRoute, ELogicalLinkChange::Same);

	Pins.Source->BreakLinkTo(Pins.Sibling, false);
	Pins.Source->MakeLinkTo(Replacement, false);
	TestEqual(TEXT("precondition: the source keeps two links"), Pins.Source->LinkedTo.Num(), 2);
	const ELogicalLinkChange AfterSwap =
		FK2RerouteRouter::CompareLogicalLinks(Before, FK2RerouteRouter::CollectLogicalLinks(Affected));
	TestEqual(TEXT("a sibling swapped for another pin is a change"), AfterSwap, ELogicalLinkChange::Changed);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteMergeSwapTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.LogicalLinks.MergeSiblingSwapIsDetected",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteMergeSwapTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UEdGraph* Graph = MakeGraph();
	UEdGraphPin* Merge = AddPlainPin(*Graph, FVector2D(400.0, 100.0), EGPD_Input, UEdGraphSchema_K2::PC_Exec);
	UEdGraphPin* First = AddPlainPin(*Graph, FVector2D(100.0, 100.0), EGPD_Output, UEdGraphSchema_K2::PC_Exec);
	UEdGraphPin* Second = AddPlainPin(*Graph, FVector2D(100.0, 300.0), EGPD_Output, UEdGraphSchema_K2::PC_Exec);
	UEdGraphPin* Third = AddPlainPin(*Graph, FVector2D(100.0, 500.0), EGPD_Output, UEdGraphSchema_K2::PC_Exec);
	First->MakeLinkTo(Merge, false);
	Second->MakeLinkTo(Merge, false);
	const TArray<const UEdGraphPin*> Affected = { Merge };
	const TArray<FLogicalLink> Before = FK2RerouteRouter::CollectLogicalLinks(Affected);
	TestEqual(TEXT("the merge input sees both sources"), Before.Num(), 2);

	Second->BreakLinkTo(Merge, false);
	Third->MakeLinkTo(Merge, false);
	TestEqual(TEXT("precondition: the merge input keeps two links"), Merge->LinkedTo.Num(), 2);
	const ELogicalLinkChange AfterSwap =
		FK2RerouteRouter::CompareLogicalLinks(Before, FK2RerouteRouter::CollectLogicalLinks(Affected));
	TestEqual(TEXT("a merge source swapped for another source is a change"), AfterSwap, ELogicalLinkChange::Changed);
	return true;
}

namespace
{
constexpr int32 InstallRemoveSeed = 0x4C696E6B;
constexpr int32 InstallRemoveIterations = 40;
constexpr float LinkChance = 0.8f;

struct FRandomLinkGraph
{
	UEdGraph* Graph = nullptr;
	TArray<UEdGraphPin*> Outputs;
	TArray<TPair<UEdGraphPin*, UEdGraphPin*>> Links;
};

void AddRandomDestination(FRandomLinkGraph& Fixture, FRandomStream& Random, const int32 Index)
{
	UK2Node_DeadClass* Node = AddPlainK2Node(*Fixture.Graph, FVector2D(-600.0, Index * 200.0));
	const int32 InputCount = Random.RandRange(1, 2);
	for (int32 InputIndex = 0; InputIndex < InputCount; ++InputIndex)
	{
		UEdGraphPin* Input =
			Node->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Int, FName(*FString::Printf(TEXT("In%d"), InputIndex)));
		if (Random.FRand() >= LinkChance) { continue; }
		UEdGraphPin* Output = Fixture.Outputs[Random.RandRange(0, Fixture.Outputs.Num() - 1)];
		Output->MakeLinkTo(Input, false);
		Fixture.Links.Emplace(Output, Input);
	}
}

[[nodiscard]]
FRandomLinkGraph MakeRandomLinkGraph(FRandomStream& Random)
{
	FRandomLinkGraph Fixture;
	Fixture.Graph = MakeGraph();
	const int32 SourceCount = Random.RandRange(1, 3);
	for (int32 Index = 0; Index < SourceCount; ++Index)
	{
		Fixture.Outputs.Add(
			AddPlainPin(*Fixture.Graph, FVector2D(0.0, Index * 200.0), EGPD_Output, UEdGraphSchema_K2::PC_Int)
		);
	}
	const int32 DestinationCount = Random.RandRange(1, 4);
	for (int32 Index = 0; Index < DestinationCount; ++Index)
	{
		AddRandomDestination(Fixture, Random, Index);
	}
	return Fixture;
}

[[nodiscard]]
TArray<FVector2D> RandomWaypoints(FRandomStream& Random, const int32 RouteIndex)
{
	TArray<FVector2D> Waypoints;
	const int32 KnotCount = Random.RandRange(1, 3);
	for (int32 Knot = 0; Knot < KnotCount; ++Knot)
	{
		Waypoints.Add(FVector2D(-100.0 - 64.0 * Knot, 48.0 * RouteIndex + 32.0 * Knot));
	}
	return Waypoints;
}

[[nodiscard]]
FReroutePlan MakeRandomPlan(const FRandomLinkGraph& Fixture, FRandomStream& Random, const int32 Iteration)
{
	TArray<int32> Order;
	for (int32 Index = 0; Index < Fixture.Links.Num(); ++Index)
	{
		Order.Add(Index);
	}
	for (int32 Index = Order.Num() - 1; Index > 0; --Index)
	{
		Order.Swap(Index, Random.RandRange(0, Index));
	}
	FReroutePlan Plan;
	const int32 RouteCount = FMath::Min(Order.Num(), Random.RandRange(1, 2));
	for (int32 RouteIndex = 0; RouteIndex < RouteCount; ++RouteIndex)
	{
		const TPair<UEdGraphPin*, UEdGraphPin*>& Link = Fixture.Links[Order[RouteIndex]];
		const FString Key = FString::Printf(TEXT("Property.%d.%d"), Iteration, RouteIndex);
		Plan.Routes.Add(MakePlannedRoute(*Link.Key, *Link.Value, Key, RandomWaypoints(Random, RouteIndex)));
	}
	return Plan;
}

[[nodiscard]]
FString DescribeRandomCase(const FRandomLinkGraph& Fixture, const FReroutePlan& Plan, const int32 Iteration)
{
	TArray<FString> Links;
	for (const TPair<UEdGraphPin*, UEdGraphPin*>& Link : Fixture.Links)
	{
		Links.Add(
			FString::Printf(
				TEXT("%s->%s.%s"),
				*Link.Key->GetOwningNode()->GetName(),
				*Link.Value->GetOwningNode()->GetName(),
				*Link.Value->PinName.ToString()
			)
		);
	}
	TArray<FString> Routes;
	for (const FPlannedReroute& Route : Plan.Routes)
	{
		Routes.Add(FString::Printf(TEXT("%s with %d knots"), *Route.Edge.StableKey, Route.Waypoints.Num()));
	}
	return FString::Printf(
		TEXT("seed %d iteration %d; links [%s]; routes [%s]"),
		InstallRemoveSeed,
		Iteration,
		*FString::Join(Links, TEXT(", ")),
		*FString::Join(Routes, TEXT(", "))
	);
}

[[nodiscard]]
TOptional<FString> InstallRandomRoutes(UEdGraph& Graph, const FReroutePlan& Plan, const TArray<FString>& Before)
{
	const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(Graph, Plan);
	if (Result.RoutedWires != Plan.Routes.Num() || Result.HasFatalError())
	{
		return FString::Printf(
			TEXT("installed %d of %d routes: %s"),
			Result.RoutedWires,
			Plan.Routes.Num(),
			*FString::Join(Result.Diagnostics, TEXT(" | "))
		);
	}
	if (LogicalLinkNames(Graph) != Before) { return FString(TEXT("installing changed the logical links")); }
	return {};
}

[[nodiscard]]
TOptional<FString> RemoveRoutedKnots(UEdGraph& Graph, const TArray<FString>& Before)
{
	StripGeneratedMarkers(Graph);
	FK2RerouteCleanup Cleanup;
	Cleanup.Find(Graph, AllNodesOf(Graph));
	const TValueOrError<void, FString> Applied = Cleanup.Apply(Graph);
	if (Applied.HasError()) { return Applied.GetError(); }
	const bool bKnotRemains = Graph.Nodes.ContainsByPredicate([](const TObjectPtr<UEdGraphNode>& Node)
															  { return Node != nullptr && Node->IsA<UK2Node_Knot>(); });
	if (bKnotRemains) { return FString(TEXT("a reroute knot remained after removal")); }
	if (LogicalLinkNames(Graph) != Before) { return FString(TEXT("removing changed the logical links")); }
	return {};
}

[[nodiscard]]
TOptional<FString> CheckInstallThenRemove(FRandomStream& Random, const int32 Iteration)
{
	const FRandomLinkGraph Fixture = MakeRandomLinkGraph(Random);
	if (Fixture.Links.IsEmpty()) { return {}; }
	const FReroutePlan Plan = MakeRandomPlan(Fixture, Random, Iteration);
	const TArray<FString> Before = LogicalLinkNames(*Fixture.Graph);
	TOptional<FString> Failure = InstallRandomRoutes(*Fixture.Graph, Plan, Before);
	if (!Failure.IsSet()) { Failure = RemoveRoutedKnots(*Fixture.Graph, Before); }
	if (!Failure.IsSet()) { return {}; }
	return FString::Printf(TEXT("%s; %s"), *Failure.GetValue(), *DescribeRandomCase(Fixture, Plan, Iteration));
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteInstallRemovePropertyTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.LogicalLinks.InstallThenRemoveProperty",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteInstallRemovePropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FRandomStream Random(InstallRemoveSeed);
	int32 Failures = 0;
	for (int32 Iteration = 0; Iteration < InstallRemoveIterations; ++Iteration)
	{
		const TOptional<FString> Failure = CheckInstallThenRemove(Random, Iteration);
		if (!Failure.IsSet()) { continue; }
		if (++Failures <= MaxLoggedFailures) { AddError(Failure.GetValue()); }
	}
	TestEqual(TEXT("every random graph keeps its logical links"), Failures, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteOrdinalCanonicalTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.GeneratedRoute.OrdinalMustBeCanonical",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteOrdinalCanonicalTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FString StableKey = TEXT("Ordinal.Canonical");
	FRouteFixture Fixture = MakeBackwardFixture();
	const FRerouteResult Result = RouteEdge(Fixture, MakeEdge(Fixture, StableKey));
	const TArray<UK2Node_Knot*> Knots = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, StableKey);
	if (!TestTrue(TEXT("precondition: the route has knots"), Result.WasModified() && !Knots.IsEmpty()))
	{
		return false;
	}
	FMetaData& MetaData = Fixture.Graph->GetOutermost()->GetMetaData();
	TestTrue(
		TEXT("the canonical ordinal is accepted"), FK2RerouteRouter::FindGeneratedRoute(*Fixture.Graph, StableKey).IsSet()
	);
	const TCHAR* const NonCanonicalZeros[] = {
		TEXT("00"),  TEXT("+0"),  TEXT("-0"),     TEXT(" 0"),     TEXT("0 "),         TEXT(""),
		TEXT("0x0"), TEXT("0.0"), TEXT("\u0660"), TEXT("\uFF10"), TEXT("4294967296"), TEXT("-4294967296"),
	};
	for (const TCHAR* Text : NonCanonicalZeros)
	{
		MetaData.SetValue(Knots[0], RouteOrdinalMetadataKey, Text);
		TestFalse(
			FString::Printf(TEXT("the ordinal text '%s' is rejected"), Text),
			FK2RerouteRouter::FindGeneratedRoute(*Fixture.Graph, StableKey).IsSet()
		);
	}
	MetaData.SetValue(Knots[0], RouteOrdinalMetadataKey, TEXT("0"));
	TestTrue(
		TEXT("the restored canonical ordinal is accepted again"),
		FK2RerouteRouter::FindGeneratedRoute(*Fixture.Graph, StableKey).IsSet()
	);
	return true;
}

namespace
{
constexpr int32 GuidOrderSeed = 0x47554944;
constexpr int32 RandomGuidCount = 96;
constexpr int32 GuidFieldCount = 4;

[[nodiscard]]
TArray<FGuid> EdgeGuids()
{
	return {
		FGuid(0u, 0u, 0u, 0u),          FGuid(MAX_uint32, MAX_uint32, MAX_uint32, MAX_uint32),
		FGuid(0x9u, 0u, 0u, 0u),        FGuid(0xAu, 0u, 0u, 0u),
		FGuid(0x7FFFFFFFu, 0u, 0u, 0u), FGuid(0x80000000u, 0u, 0u, 0u),
		FGuid(1u, 0x9u, 0u, 0u),        FGuid(1u, 0xAu, 0u, 0u),
		FGuid(1u, 1u, 0x9Fu, 0u),       FGuid(1u, 1u, 0xA0u, 0u),
		FGuid(1u, 1u, 1u, 0x9u),        FGuid(1u, 1u, 1u, 0xAu),
	};
}

[[nodiscard]]
FGuid RandomGuid(FRandomStream& Random, const TArray<FGuid>& Existing)
{
	FGuid Guid = Existing[Random.RandRange(0, Existing.Num() - 1)];
	for (int32 Field = Random.RandRange(0, GuidFieldCount - 1); Field < GuidFieldCount; ++Field)
	{
		Guid[Field] = Random.GetUnsignedInt();
	}
	return Guid;
}

[[nodiscard]]
TArray<FGuid> GuidOrderCases()
{
	FRandomStream Random(GuidOrderSeed);
	TArray<FGuid> Guids = EdgeGuids();
	const int32 TotalCount = Guids.Num() + RandomGuidCount;
	while (Guids.Num() < TotalCount)
	{
		Guids.Add(RandomGuid(Random, Guids));
	}
	return Guids;
}

[[nodiscard]]
TOptional<FString> GuidOrderMismatch(const FGuid& Left, const FGuid& Right)
{
	const FString LeftText = Left.ToString(EGuidFormats::Digits);
	const FString RightText = Right.ToString(EGuidFormats::Digits);
	const bool bFieldLess = Left < Right;
	const bool bTextLess = LeftText < RightText;
	if (bFieldLess == bTextLess) { return {}; }
	return FString::Printf(
		TEXT("seed %d: %s < %s is %d by fields and %d by text"),
		GuidOrderSeed,
		*LeftText,
		*RightText,
		bFieldLess ? 1 : 0,
		bTextLess ? 1 : 0
	);
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteGuidOrderPropertyTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.GeneratedRoute.GuidOrderMatchesDigitsTextProperty",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteGuidOrderPropertyTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const TArray<FGuid> Guids = GuidOrderCases();
	int32 Mismatches = 0;
	for (const FGuid& Left : Guids)
	{
		for (const FGuid& Right : Guids)
		{
			const TOptional<FString> Mismatch = GuidOrderMismatch(Left, Right);
			if (!Mismatch.IsSet()) { continue; }
			if (++Mismatches <= MaxLoggedFailures) { AddError(*Mismatch); }
		}
	}
	TestEqual(TEXT("GUID field order equals Digits text order"), Mismatches, 0);
	return true;
}

namespace
{
enum class ETapSource : uint8
{
	SharedWithTrunk,
	Separate,
};

struct FTapFixture
{
	UEdGraph* Graph = nullptr;
	UK2Node_Knot* TrunkSource = nullptr;
	UK2Node_Knot* TrunkDestination = nullptr;
	UK2Node_Knot* TapSource = nullptr;
	UK2Node_Knot* TapDestination = nullptr;
};

[[nodiscard]]
FTapFixture MakeTapFixture(const ETapSource TapSource)
{
	FTapFixture Fixture;
	Fixture.Graph = MakeGraph();
	Fixture.TrunkSource = AddKnot(*Fixture.Graph, FVector2D(400.0, 100.0));
	Fixture.TrunkDestination = AddKnot(*Fixture.Graph, FVector2D(100.0, 100.0));
	Fixture.TapSource = TapSource == ETapSource::SharedWithTrunk ? Fixture.TrunkSource
																 : AddKnot(*Fixture.Graph, FVector2D(400.0, 300.0));
	Fixture.TapDestination = AddKnot(*Fixture.Graph, FVector2D(100.0, 300.0));
	Connect(*Fixture.Graph, *Fixture.TrunkSource, *Fixture.TrunkDestination);
	Connect(*Fixture.Graph, *Fixture.TapSource, *Fixture.TapDestination);
	return Fixture;
}

[[nodiscard]]
FReroutePlan MakeTapPlan(const FTapFixture& Fixture)
{
	FReroutePlan Plan;
	Plan.Routes.Add(MakePlannedRoute(
		*Fixture.TrunkSource->GetOutputPin(), *Fixture.TrunkDestination->GetInputPin(), TapTrunkKey, BackwardDetour()
	));
	FPlannedReroute Tap =
		MakePlannedRoute(*Fixture.TapSource->GetOutputPin(), *Fixture.TapDestination->GetInputPin(), TapBranchKey, {});
	Tap.TapOfKey = TapTrunkKey;
	Tap.TapKnotIndex = TappedTrunkKnot;
	Plan.Routes.Add(MoveTemp(Tap));
	return Plan;
}

void ExpectSnappedSharedSourceKeepsBoth(FAutomationTestBase& Test)
{
	const FTapFixture Fixture = MakeTapFixture(ETapSource::SharedWithTrunk);
	UEdGraphPin* Shared = Fixture.TrunkSource->GetOutputPin();
	UEdGraphPin* TapInput = Fixture.TapDestination->GetInputPin();
	Shared->SetSnappedChild(TapInput);
	const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Fixture.Graph, MakeTapPlan(Fixture));
	Test.TestEqual(TEXT("a snapped shared source routes nothing"), Result.RoutedWires, 0);
	Test.TestEqual(TEXT("the trunk and the tap are skipped"), Result.SkippedWires, 2);
	Test.TestTrue(TEXT("the trunk stays direct"), HasDirectLink(*Fixture.TrunkSource, *Fixture.TrunkDestination));
	Test.TestTrue(TEXT("the tap stays direct"), HasDirectLink(*Fixture.TapSource, *Fixture.TapDestination));
	Test.TestTrue(TEXT("the shared source keeps its snap"), Shared->GetSnappedChildPin() == TapInput);
}

void ExpectSnappedTapEndsKeepTap(FAutomationTestBase& Test)
{
	const FTapFixture Fixture = MakeTapFixture(ETapSource::Separate);
	UEdGraphPin* TapOutput = Fixture.TapSource->GetOutputPin();
	UEdGraphPin* TapInput = Fixture.TapDestination->GetInputPin();
	TapOutput->SetSnappedChild(TapInput);
	const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Fixture.Graph, MakeTapPlan(Fixture));
	Test.TestEqual(TEXT("the unsnapped trunk is routed"), Result.RoutedWires, 1);
	Test.TestEqual(TEXT("the snapped tap is skipped"), Result.SkippedWires, 1);
	Test.TestTrue(
		TEXT("the tap refusal names the snap"),
		Result.Diagnostics.ContainsByPredicate([](const FString& Diagnostic)
											   { return Diagnostic.Contains(TEXT("snapped")); })
	);
	Test.TestTrue(TEXT("the tap stays direct"), HasDirectLink(*Fixture.TapSource, *Fixture.TapDestination));
	Test.TestEqual(TEXT("the tap input keeps only its source"), TapInput->LinkedTo.Num(), 1);
	Test.TestTrue(TEXT("the tap keeps its snap"), TapOutput->GetSnappedChildPin() == TapInput);
}

void ReconstructWithFreshPins(FAutomationTestBase& Test, UK2Node_Knot& Knot)
{
	const TArray<UEdGraphPin*> OldPins = Knot.Pins;
	Knot.ReconstructNode();
	// WORKAROUND: UK2Node::TryRewireOldPinsToNewPinsFast skips DestroyPinList; trash old pins like a rebuild.
	for (UEdGraphPin* OldPin : OldPins)
	{
		if (OldPin->WasTrashed()) { continue; }
		Test.TestEqual(TEXT("an old pin the fast rebuild kept has no links left"), OldPin->LinkedTo.Num(), 0);
		OldPin->BreakAllPinLinks();
		UEdGraphNode::DestroyPin(OldPin);
	}
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSnappedTapTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.Taps.SnappedTapKeepsItsDirectWire",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSnappedTapTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	ExpectSnappedSharedSourceKeepsBoth(*this);
	ExpectSnappedTapEndsKeepTap(*this);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteTapLiveEndpointsTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.Taps.PlannedTapResolvesLiveEndpoints",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteTapLiveEndpointsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FTapFixture Fixture = MakeTapFixture(ETapSource::SharedWithTrunk);
	const FReroutePlan Plan = MakeTapPlan(Fixture);
	const UEdGraphPin* PlannedTapInput = Fixture.TapDestination->GetInputPin();
	ReconstructWithFreshPins(*this, *Fixture.TapDestination);
	TestTrue(TEXT("precondition: the planned tap input pin is trashed"), PlannedTapInput->WasTrashed());
	TestTrue(TEXT("precondition: the tap is still direct"), HasDirectLink(*Fixture.TapSource, *Fixture.TapDestination));
	UEdGraphPin* LiveTapInput = Fixture.TapDestination->GetInputPin();

	const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Fixture.Graph, Plan);
	TestEqual(TEXT("the trunk and the tap are installed"), Result.RoutedWires, 2);
	TestFalse(TEXT("no fatal topology error"), Result.HasFatalError());
	const TArray<UK2Node_Knot*> Trunk = GetGeneratedKnotsForLogicalEdge(*Fixture.Graph, TapTrunkKey);
	if (!TestTrue(TEXT("the trunk has its tapped knot"), Trunk.IsValidIndex(TappedTrunkKnot))) { return false; }
	TestTrue(
		TEXT("the live tap input reads from the trunk knot"),
		Trunk[TappedTrunkKnot]->GetOutputPin()->LinkedTo.Contains(LiveTapInput)
	);
	TestEqual(TEXT("the live tap input has one link"), LiveTapInput->LinkedTo.Num(), 1);
	TestFalse(TEXT("the tap is no longer direct"), HasDirectLink(*Fixture.TapSource, *Fixture.TapDestination));
	return true;
}

namespace
{
constexpr double WithinParallelTolerance = 4.0e-9;
constexpr double BeyondParallelTolerance = 1.0e-8;

struct FSegmentBoxCase
{
	const TCHAR* Name = nullptr;
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
	FBox2D Box = FBox2D(EForceInit::ForceInit);
	ESegmentBoxContact Expected = ESegmentBoxContact::Apart;
};

struct FBoxOverlapCase
{
	const TCHAR* Name = nullptr;
	FBox2D Other = FBox2D(EForceInit::ForceInit);
	EBoxOverlap Expected = EBoxOverlap::None;
};

struct FSegmentPairCase
{
	const TCHAR* Name = nullptr;
	FVector2D FirstStart = FVector2D::ZeroVector;
	FVector2D FirstEnd = FVector2D::ZeroVector;
	FVector2D SecondStart = FVector2D::ZeroVector;
	FVector2D SecondEnd = FVector2D::ZeroVector;
	double Margin = 0.0;
	EBroadPhase Expected = EBroadPhase::MayMeet;
};

struct FSegmentBoxMarginCase
{
	const TCHAR* Name = nullptr;
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
	FBox2D Box = FBox2D(EForceInit::ForceInit);
	EBroadPhase Expected = EBroadPhase::MayMeet;
};

constexpr double BroadPhaseMargin = 1.0;
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSegmentBoxTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.Geometry.SegmentTouchesClosedBox",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSegmentBoxTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FBox2D Box(FVector2D(0.0, 0.0), FVector2D(10.0, 10.0));
	const FBox2D ZeroWidth(FVector2D(10.0, 0.0), FVector2D(10.0, 10.0));
	const FSegmentBoxCase Cases[] = {
		{ TEXT("inside"),								   FVector2D(2.0,  2.0),   FVector2D(8.0,  8.0),    Box, ESegmentBoxContact::Touches },
		{ TEXT("crossing"),								 FVector2D(-5.0, 5.0),   FVector2D(15.0, 5.0),    Box, ESegmentBoxContact::Touches },
		{ TEXT("along an edge"),                            FVector2D(-5.0, 10.0),  FVector2D(15.0, 10.0),   Box, ESegmentBoxContact::Touches },
		{ TEXT("ending on an edge"),                        FVector2D(-5.0, 5.0),   FVector2D(0.0,  5.0),    Box, ESegmentBoxContact::Touches },
		{ TEXT("through a corner only"),                    FVector2D(-1.0, 1.0),   FVector2D(1.0,  -1.0),   Box, ESegmentBoxContact::Touches },
		{ TEXT("just outside a corner"),                    FVector2D(-1.0, 0.999), FVector2D(1.0,  -1.001), Box, ESegmentBoxContact::Apart   },
		{ TEXT("zero length inside"),                       FVector2D(5.0,  5.0),   FVector2D(5.0,  5.0),    Box, ESegmentBoxContact::Touches },
		{ TEXT("zero length on an edge"),                   FVector2D(10.0, 5.0),   FVector2D(10.0, 5.0),    Box, ESegmentBoxContact::Touches },
		{ TEXT("zero length outside"),                      FVector2D(11.0, 5.0),   FVector2D(11.0, 5.0),    Box, ESegmentBoxContact::Apart   },
		{ TEXT("on an edge line past the corner"),          FVector2D(11.0, 10.0),  FVector2D(20.0, 10.0),   Box, ESegmentBoxContact::Apart   },
		{ TEXT("parallel above an edge"),                   FVector2D(-5.0, 10.5),  FVector2D(15.0, 10.5),   Box, ESegmentBoxContact::Apart   },
		{ TEXT("an x step within 1e-8 counts as parallel"),
         FVector2D(10.0 - WithinParallelTolerance,                          -5.0),
         FVector2D(10.0 + WithinParallelTolerance,                                                  15.0),
         ZeroWidth,																							   ESegmentBoxContact::Apart   },
		{ TEXT("an x step above 1e-8 is clipped"),
         FVector2D(10.0 - BeyondParallelTolerance,                          -5.0),
         FVector2D(10.0 + BeyondParallelTolerance,                                                  15.0),
         ZeroWidth,																							   ESegmentBoxContact::Touches },
	};
	for (const FSegmentBoxCase& Case : Cases)
	{
		TestEqual(Case.Name, FK2RerouteRouter::SegmentTouchesClosedBox(Case.Start, Case.End, Case.Box), Case.Expected);
		TestEqual(
			FString::Printf(TEXT("%s, reversed"), Case.Name),
			FK2RerouteRouter::SegmentTouchesClosedBox(Case.End, Case.Start, Case.Box),
			Case.Expected
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteKnotOverlapTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.Geometry.KnotBoxesNeedPositiveAreaOverlap",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteKnotOverlapTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FBox2D Box(FVector2D(0.0, 0.0), FVector2D(10.0, 10.0));
	const FBoxOverlapCase Cases[] = {
		{ TEXT("sharing an edge"), FBox2D(FVector2D(10.0, 0.0), FVector2D(20.0, 10.0)), EBoxOverlap::None },
		{ TEXT("sharing a corner"), FBox2D(FVector2D(10.0, 10.0), FVector2D(20.0, 20.0)), EBoxOverlap::None },
		{ TEXT("overlapping by half a unit"), FBox2D(FVector2D(9.5, 0.0), FVector2D(20.0, 10.0)), EBoxOverlap::PositiveArea },
		{ TEXT("inside"), FBox2D(FVector2D(2.0, 2.0), FVector2D(8.0, 8.0)), EBoxOverlap::PositiveArea },
		{ TEXT("invalid"), FBox2D(EForceInit::ForceInit), EBoxOverlap::None },
		{ TEXT("a point strictly inside"), FBox2D(FVector2D(5.0, 5.0), FVector2D(5.0, 5.0)), EBoxOverlap::PositiveArea },
		{ TEXT("a point on an edge"), FBox2D(FVector2D(10.0, 5.0), FVector2D(10.0, 5.0)), EBoxOverlap::None },
		{ TEXT("separated"), FBox2D(FVector2D(11.0, 0.0), FVector2D(20.0, 10.0)), EBoxOverlap::None },
	};
	for (const FBoxOverlapCase& Case : Cases)
	{
		TestEqual(Case.Name, FK2RerouteRouter::KnotBoxesOverlap(Box, Case.Other), Case.Expected);
		TestEqual(
			FString::Printf(TEXT("%s, swapped"), Case.Name), FK2RerouteRouter::KnotBoxesOverlap(Case.Other, Box), Case.Expected
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteCrossProductTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.Geometry.CrossProduct",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteCrossProductTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestEqual(TEXT("x then y is positive"), FK2RerouteRouter::Cross(FVector2D(1.0, 0.0), FVector2D(0.0, 1.0)), 1.0);
	TestEqual(TEXT("y then x is negative"), FK2RerouteRouter::Cross(FVector2D(0.0, 1.0), FVector2D(1.0, 0.0)), -1.0);
	TestEqual(TEXT("parallel vectors give zero"), FK2RerouteRouter::Cross(FVector2D(2.0, 4.0), FVector2D(1.0, 2.0)), 0.0);
	TestEqual(TEXT("a zero vector gives zero"), FK2RerouteRouter::Cross(FVector2D::ZeroVector, FVector2D(5.0, 7.0)), 0.0);
	TestEqual(
		TEXT("left.x * right.y - left.y * right.x"), FK2RerouteRouter::Cross(FVector2D(3.0, -2.0), FVector2D(5.0, 7.0)), 31.0
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSegmentPairBroadPhaseTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.Geometry.SegmentPairBroadPhaseMargins",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSegmentPairBroadPhaseTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FVector2D Left(0.0, 0.0);
	const FVector2D Right(10.0, 0.0);
	const FSegmentPairCase Pairs[] = {
		{ TEXT("a gap equal to the margin on the right"),
         Left, Right,
         FVector2D(11.0, 0.0),
         FVector2D(20.0, 0.0),
         1.0, EBroadPhase::MayMeet },
		{ TEXT("a gap above the margin on the right"), Left, Right, FVector2D(11.5, 0.0), FVector2D(20.0, 0.0), 1.0, EBroadPhase::Apart },
		{ TEXT("a gap equal to the margin on the left"),
         Left, Right,
         FVector2D(-20.0, 0.0),
         FVector2D(-1.0, 0.0),
         1.0, EBroadPhase::MayMeet },
		{ TEXT("a gap above the margin on the left"), Left, Right, FVector2D(-20.0, 0.0), FVector2D(-1.5, 0.0), 1.0, EBroadPhase::Apart },
		{ TEXT("a gap equal to the margin above"), Left, Right, FVector2D(0.0, 1.0), FVector2D(10.0, 1.0), 1.0, EBroadPhase::MayMeet },
		{ TEXT("a gap above the margin above"), Left, Right, FVector2D(0.0, 1.5), FVector2D(10.0, 1.5), 1.0, EBroadPhase::Apart },
		{ TEXT("touching ends with no margin"), Left, Right, FVector2D(10.0, 0.0), FVector2D(20.0, 0.0), 0.0, EBroadPhase::MayMeet },
		{ TEXT("disjoint segments with overlapping boxes"),
         FVector2D(0.0, 0.0),
         FVector2D(10.0, 10.0),
         FVector2D(0.0, 10.0),
         FVector2D(4.0, 6.0),
         0.0, EBroadPhase::MayMeet },
		{ TEXT("a point within the margin"),
         FVector2D(5.0, 5.0),
         FVector2D(5.0, 5.0),
         FVector2D(7.0, 5.0),
         FVector2D(9.0, 5.0),
         2.0, EBroadPhase::MayMeet },
		{ TEXT("a point beyond the margin"),
         FVector2D(5.0, 5.0),
         FVector2D(5.0, 5.0),
         FVector2D(7.0, 5.0),
         FVector2D(9.0, 5.0),
         1.0, EBroadPhase::Apart },
	};
	for (const FSegmentPairCase& Case : Pairs)
	{
		TestEqual(
			Case.Name,
			FK2RerouteRouter::SegmentsBroadPhase(Case.FirstStart, Case.FirstEnd, Case.SecondStart, Case.SecondEnd, Case.Margin),
			Case.Expected
		);
		TestEqual(
			FString::Printf(TEXT("%s, swapped"), Case.Name),
			FK2RerouteRouter::SegmentsBroadPhase(Case.SecondStart, Case.SecondEnd, Case.FirstStart, Case.FirstEnd, Case.Margin),
			Case.Expected
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteSegmentBoxBroadPhaseTest,
	"Project.Unit Tests.GraphFormatter.K2Routing.Geometry.SegmentBoxBroadPhaseMargins",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteSegmentBoxBroadPhaseTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FBox2D Box(FVector2D(0.0, 0.0), FVector2D(10.0, 10.0));
	const FSegmentBoxMarginCase Boxes[] = {
		{ TEXT("a gap equal to the margin right of the box"), FVector2D(11.0,  5.0),   FVector2D(20.0, 5.0),   Box, EBroadPhase::MayMeet },
		{ TEXT("a gap above the margin right of the box"),    FVector2D(11.5,  5.0),   FVector2D(20.0, 5.0),   Box, EBroadPhase::Apart   },
		{ TEXT("a gap equal to the margin left of the box"),  FVector2D(-20.0, 5.0),   FVector2D(-1.0, 5.0),   Box, EBroadPhase::MayMeet },
		{ TEXT("a gap above the margin left of the box"),     FVector2D(-20.0, 5.0),   FVector2D(-1.5, 5.0),   Box, EBroadPhase::Apart   },
		{ TEXT("a gap equal to the margin below the box"),    FVector2D(0.0,   -1.0),  FVector2D(10.0, -1.0),  Box, EBroadPhase::MayMeet },
		{ TEXT("a gap above the margin below the box"),       FVector2D(0.0,   -1.5),  FVector2D(10.0, -1.5),  Box, EBroadPhase::Apart   },
		{ TEXT("a gap above the margin above the box"),       FVector2D(0.0,   11.5),  FVector2D(10.0, 11.5),  Box, EBroadPhase::Apart   },
		{ TEXT("crossing the box"),                           FVector2D(-5.0,  5.0),   FVector2D(15.0, 5.0),   Box, EBroadPhase::MayMeet },
		{ TEXT("an invalid box is never apart"),
         FVector2D(100.0,													  100.0),
         FVector2D(200.0,																			  200.0),
         FBox2D(EForceInit::ForceInit),
         EBroadPhase::MayMeet																											},
	};
	for (const FSegmentBoxMarginCase& Case : Boxes)
	{
		TestEqual(
			Case.Name, FK2RerouteRouter::SegmentBoxBroadPhase(Case.Start, Case.End, Case.Box, BroadPhaseMargin), Case.Expected
		);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2RerouteCleanupSnappedWireTest,
	"Project.Unit Tests.GraphFormatter.RerouteCleanup.KeepsSnappedDirectWireOnSharedSource",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2RerouteCleanupSnappedWireTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UEdGraph* Graph = MakeGraph();
	UEdGraphPin* Source = AddPlainPin(*Graph, FVector2D(0.0, 0.0), EGPD_Output, UEdGraphSchema_K2::PC_Int);
	UEdGraphPin* SnappedReader = AddPlainPin(*Graph, FVector2D(300.0, 0.0), EGPD_Input, UEdGraphSchema_K2::PC_Int);
	UEdGraphPin* KnotReader = AddPlainPin(*Graph, FVector2D(300.0, 200.0), EGPD_Input, UEdGraphSchema_K2::PC_Int);
	UK2Node_Knot* Knot = AddKnot(*Graph, FVector2D(150.0, 200.0));
	Knot->GetInputPin()->PinType.PinCategory = UEdGraphSchema_K2::PC_Int;
	Knot->GetOutputPin()->PinType.PinCategory = UEdGraphSchema_K2::PC_Int;
	Source->MakeLinkTo(SnappedReader, false);
	Source->MakeLinkTo(Knot->GetInputPin(), false);
	Knot->GetOutputPin()->MakeLinkTo(KnotReader, false);
	Source->SetSnappedChild(SnappedReader);

	FK2RerouteCleanup Cleanup;
	Cleanup.Find(*Graph, AllNodesOf(*Graph));
	TestEqual(TEXT("the unsnapped reroute is found"), Cleanup.GetKnots().Num(), 1);
	const TValueOrError<void, FString> Applied = Cleanup.Apply(*Graph);
	TestTrue(TEXT("the cleanup applies"), Applied.HasValue());
	TestFalse(TEXT("the reroute is removed"), Graph->Nodes.Contains(Knot));
	TestTrue(TEXT("the reader is linked directly"), Source->LinkedTo.Contains(KnotReader));
	TestTrue(TEXT("the snapped wire stays"), Source->LinkedTo.Contains(SnappedReader));
	TestTrue(TEXT("the source keeps its snapped child"), Source->GetSnappedChildPin() == SnappedReader);
	TestFalse(TEXT("the new direct wire is not snapped"), KnotReader->IsSnapped());
	return true;
}
} // namespace GraphFormatter::K2::Tests

#endif
