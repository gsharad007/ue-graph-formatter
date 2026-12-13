/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "FormatterBlueprintLibrary.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace GraphFormatter::Tests
{
namespace
{
const FVector2D LifetimeNodeSize(120.0, 60.0);
constexpr double LifetimeTolerance = 0.01;

struct FVerticalPair
{
	UFormatterNode* Top = nullptr;
	UFormatterNode* Bottom = nullptr;
};

struct FVerticalPairs
{
	UFormatterGraph* Graph = nullptr;
	FVerticalPair First;
	FVerticalPair Second;
};

[[nodiscard]]
FVerticalPair AddVerticalPair(UFormatterGraph* Graph, const double X)
{
	FVerticalPair Pair;
	Pair.Top = UGraphLayoutLibrary::AddNode(Graph, FVector2D(X, 0.0), LifetimeNodeSize);
	Pair.Bottom = UGraphLayoutLibrary::AddNode(Graph, FVector2D(X, 200.0), LifetimeNodeSize);
	UGraphLayoutLibrary::Connect(
		UGraphLayoutLibrary::AddPin(Pair.Top, FVector2D(60.0, 60.0), EFormatterPinDirection::Out),
		UGraphLayoutLibrary::AddPin(Pair.Bottom, FVector2D(60.0, 0.0), EFormatterPinDirection::In)
	);
	return Pair;
}

[[nodiscard]]
FVerticalPairs MakeVerticalPairs()
{
	FVerticalPairs Result;
	Result.Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Vertical);
	Result.First = AddVerticalPair(Result.Graph, 0.0);
	Result.Second = AddVerticalPair(Result.Graph, 400.0);
	return Result;
}

void TestVerticalPairs(FAutomationTestBase& Test, const FVerticalPairs& Fixture, const TCHAR* Pass)
{
	const TMap<UFormatterNode*, FBox2D> Bounds = UGraphLayoutLibrary::GetBoundMap(Fixture.Graph);
	if (!Test.TestEqual(*FString::Printf(TEXT("%s: every node has a bound"), Pass), Bounds.Num(), 4)) { return; }
	for (const FVerticalPair& Pair : { Fixture.First, Fixture.Second })
	{
		Test.TestTrue(
			*FString::Printf(TEXT("%s: each chain runs top to bottom"), Pass),
			Bounds.FindRef(Pair.Top).Max.Y <= Bounds.FindRef(Pair.Bottom).Min.Y
		);
	}
	const FBox2D FirstBox = Bounds.FindRef(Fixture.First.Top) + Bounds.FindRef(Fixture.First.Bottom);
	const FBox2D SecondBox = Bounds.FindRef(Fixture.Second.Top) + Bounds.FindRef(Fixture.Second.Bottom);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: the second chain is right of the first"), Pass), SecondBox.Min.X >= FirstBox.Max.X
	);
	Test.TestTrue(*FString::Printf(TEXT("%s: the chains share rows"), Pass), SecondBox.Min.Y < FirstBox.Max.Y);
}

void TestShiftedBound(FAutomationTestBase& Test, const FString& What, const FBox2D& Actual, const FBox2D& Expected)
{
	Test.TestTrue(
		*FString::Printf(TEXT("%s (actual %s, expected %s)"), *What, *Actual.ToString(), *Expected.ToString()),
		Actual.Min.Equals(Expected.Min, LifetimeTolerance) && Actual.Max.Equals(Expected.Max, LifetimeTolerance)
	);
}

struct FLongEdgeGraph
{
	UFormatterGraph* Graph = nullptr;
	UFormatterNode* Source = nullptr;
	UFormatterNode* Middle = nullptr;
	UFormatterNode* Sink = nullptr;
};

FLongEdgeGraph MakeLongEdgeGraph()
{
	FLongEdgeGraph Result;
	Result.Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Vertical);
	Result.Source = UGraphLayoutLibrary::AddNode(Result.Graph, FVector2D(0.0, 0.0), LifetimeNodeSize);
	Result.Middle = UGraphLayoutLibrary::AddNode(Result.Graph, FVector2D(0.0, 200.0), LifetimeNodeSize);
	Result.Sink = UGraphLayoutLibrary::AddNode(Result.Graph, FVector2D(0.0, 400.0), LifetimeNodeSize);
	UFormatterPin* SourceToMiddle =
		UGraphLayoutLibrary::AddPin(Result.Source, FVector2D(40.0, 60.0), EFormatterPinDirection::Out);
	UFormatterPin* SourceToSink =
		UGraphLayoutLibrary::AddPin(Result.Source, FVector2D(80.0, 60.0), EFormatterPinDirection::Out);
	UFormatterPin* MiddleIn = UGraphLayoutLibrary::AddPin(Result.Middle, FVector2D(60.0, 0.0), EFormatterPinDirection::In);
	UFormatterPin* MiddleOut =
		UGraphLayoutLibrary::AddPin(Result.Middle, FVector2D(60.0, 60.0), EFormatterPinDirection::Out);
	UFormatterPin* SinkFromMiddle =
		UGraphLayoutLibrary::AddPin(Result.Sink, FVector2D(40.0, 0.0), EFormatterPinDirection::In);
	UFormatterPin* SinkFromSource =
		UGraphLayoutLibrary::AddPin(Result.Sink, FVector2D(80.0, 0.0), EFormatterPinDirection::In);
	UGraphLayoutLibrary::Connect(SourceToMiddle, MiddleIn);
	UGraphLayoutLibrary::Connect(MiddleOut, SinkFromMiddle);
	UGraphLayoutLibrary::Connect(SourceToSink, SinkFromSource);
	return Result;
}

bool TestVerticalLayerOrder(FAutomationTestBase& Test, const FLongEdgeGraph& Fixture, const TCHAR* Pass)
{
	const TMap<UFormatterNode*, FBox2D> Bounds = UGraphLayoutLibrary::GetBoundMap(Fixture.Graph);
	if (!Test.TestEqual(*FString::Printf(TEXT("%s: every node has a bound"), Pass), Bounds.Num(), 3)) { return false; }
	const FBox2D* Source = Bounds.Find(Fixture.Source);
	const FBox2D* Middle = Bounds.Find(Fixture.Middle);
	const FBox2D* Sink = Bounds.Find(Fixture.Sink);
	if (Source == nullptr || Middle == nullptr || Sink == nullptr)
	{
		Test.AddError(FString::Printf(TEXT("%s: bounds belong to the added nodes"), Pass));
		return false;
	}
	Test.TestTrue(
		*FString::Printf(TEXT("%s: source layer is above the middle layer"), Pass), Source->Max.Y <= Middle->Min.Y
	);
	Test.TestTrue(*FString::Printf(TEXT("%s: middle layer is above the sink layer"), Pass), Middle->Max.Y <= Sink->Min.Y);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: total bound is valid"), Pass), UGraphLayoutLibrary::GetTotalBound(Fixture.Graph).bIsValid
	);
	return true;
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphFormatTwiceTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.FormatSameGraphTwice",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphFormatTwiceTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FLongEdgeGraph Fixture = MakeLongEdgeGraph();

	UGraphLayoutLibrary::Format(Fixture.Graph);
	TestEqual(TEXT("first Format adds one dummy node for the long edge"), Fixture.Graph->Graph->Nodes.Num(), 4);
	TestVerticalLayerOrder(*this, Fixture, TEXT("first Format"));

	UGraphLayoutLibrary::Format(Fixture.Graph);
	TestVerticalLayerOrder(*this, Fixture, TEXT("second Format"));

	UGraphLayoutLibrary::DestroyGraph(Fixture.Graph);
	TestNull(TEXT("DestroyGraph clears the native graph"), Fixture.Graph->Graph);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphNullAndDestroyedTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.NullAndDestroyedGraphs",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphNullAndDestroyedTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UGraphLayoutLibrary::DestroyGraph(nullptr);
	UGraphLayoutLibrary::Format(nullptr);
	TestFalse(TEXT("a null graph has no bound"), UGraphLayoutLibrary::GetTotalBound(nullptr).bIsValid);
	TestNull(
		TEXT("AddNode rejects a null graph"), UGraphLayoutLibrary::AddNode(nullptr, FVector2D::ZeroVector, LifetimeNodeSize)
	);

	UFormatterGraph* Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Horizontal);
	TestNotNull(
		TEXT("AddNode works on a live graph"), UGraphLayoutLibrary::AddNode(Graph, FVector2D::ZeroVector, LifetimeNodeSize)
	);
	UGraphLayoutLibrary::DestroyGraph(Graph);
	TestNull(TEXT("DestroyGraph clears the native graph"), Graph->Graph);

	UGraphLayoutLibrary::DestroyGraph(Graph);
	UGraphLayoutLibrary::Format(Graph);
	TestNull(
		TEXT("AddNode rejects a destroyed graph"),
		UGraphLayoutLibrary::AddNode(Graph, FVector2D::ZeroVector, LifetimeNodeSize)
	);
	TestEqual(TEXT("a destroyed graph has no bounds"), UGraphLayoutLibrary::GetBoundMap(Graph).Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphSubGraphOwnershipTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.SubGraphOwnership",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphSubGraphOwnershipTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UFormatterGraph* SubGraph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Vertical);
	UFormatterNode* InnerTop = UGraphLayoutLibrary::AddNode(SubGraph, FVector2D(0.0, 0.0), LifetimeNodeSize);
	UFormatterNode* InnerBottom = UGraphLayoutLibrary::AddNode(SubGraph, FVector2D(0.0, 200.0), LifetimeNodeSize);
	UFormatterPin* InnerOut = UGraphLayoutLibrary::AddPin(InnerTop, FVector2D(60.0, 60.0), EFormatterPinDirection::Out);
	UFormatterPin* InnerIn = UGraphLayoutLibrary::AddPin(InnerBottom, FVector2D(60.0, 0.0), EFormatterPinDirection::In);
	UGraphLayoutLibrary::Connect(InnerOut, InnerIn);
	UGraphLayoutLibrary::Format(SubGraph);

	UFormatterGraph* Other = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Vertical);
	UFormatterNode* Outer = UGraphLayoutLibrary::AddNode(Other, FVector2D(400.0, 0.0), LifetimeNodeSize);
	UFormatterPin* OuterIn = UGraphLayoutLibrary::AddPin(Outer, FVector2D(60.0, 0.0), EFormatterPinDirection::In);
	AddExpectedMessagePlain(TEXT("Connect: the pins belong to different graphs"), ELogVerbosity::Warning);
	UGraphLayoutLibrary::Connect(InnerOut, OuterIn);
	TestEqual(TEXT("a cross-graph edge is not created"), InnerTop->Node->OutEdges.Num(), 1);
	TestEqual(TEXT("a cross-graph edge has no reverse side"), Outer->Node->InEdges.Num(), 0);
	UGraphLayoutLibrary::DestroyGraph(Other);

	UFormatterGraph* Parent = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Vertical);
	AddExpectedMessagePlain(
		TEXT("AddNode: the sub-graph"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2
	);
	TestNull(
		TEXT("a graph cannot become its own sub-graph"),
		UGraphLayoutLibrary::AddNode(Parent, FVector2D::ZeroVector, LifetimeNodeSize, Parent)
	);
	UFormatterNode* Group = UGraphLayoutLibrary::AddNode(Parent, FVector2D::ZeroVector, LifetimeNodeSize, SubGraph);
	TestNotNull(TEXT("a formatted graph can be attached as a sub-graph"), Group);
	TestNull(TEXT("the node owns the sub-graph after attach"), SubGraph->Graph);
	TestNull(
		TEXT("an attached sub-graph cannot be attached again"),
		UGraphLayoutLibrary::AddNode(Parent, FVector2D::ZeroVector, LifetimeNodeSize, SubGraph)
	);

	UGraphLayoutLibrary::Format(Parent);
	if (TestNotNull(TEXT("the parent graph survives Format"), Parent->Graph))
	{
		TestEqual(TEXT("sub-graph nodes are not owned by the parent"), Parent->Graph->Nodes.Num(), 1);
	}
	const TMap<UFormatterNode*, FBox2D> Bounds = UGraphLayoutLibrary::GetBoundMap(Parent);
	TestTrue(TEXT("the group node has a bound"), Bounds.Contains(Group));
	TestTrue(
		TEXT("sub-graph nodes are reported through the group"), Bounds.Contains(InnerTop) && Bounds.Contains(InnerBottom)
	);

	UGraphLayoutLibrary::DestroyGraph(SubGraph);
	UGraphLayoutLibrary::DestroyGraph(Parent);
	TestNull(TEXT("DestroyGraph clears the parent graph"), Parent->Graph);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphReformatDisconnectedTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.ReformatDisconnectedGraphKeepsItsNodes",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphReformatDisconnectedTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UFormatterGraph* Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Horizontal);
	UFormatterNode* First = UGraphLayoutLibrary::AddNode(Graph, FVector2D(0.0, 0.0), LifetimeNodeSize);
	UFormatterNode* Second = UGraphLayoutLibrary::AddNode(Graph, FVector2D(0.0, 300.0), LifetimeNodeSize);
	UGraphLayoutLibrary::Format(Graph);
	TestEqual(TEXT("the first Format places both unconnected nodes"), UGraphLayoutLibrary::GetBoundMap(Graph).Num(), 2);

	UFormatterNode* Third = UGraphLayoutLibrary::AddNode(Graph, FVector2D(0.0, 600.0), LifetimeNodeSize);
	UGraphLayoutLibrary::Format(Graph);
	const TMap<UFormatterNode*, FBox2D> Bounds = UGraphLayoutLibrary::GetBoundMap(Graph);
	TestEqual(TEXT("the second Format places all three nodes"), Bounds.Num(), 3);
	TestTrue(
		TEXT("every handle keeps its bound"), Bounds.Contains(First) && Bounds.Contains(Second) && Bounds.Contains(Third)
	);
	UGraphLayoutLibrary::DestroyGraph(Graph);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphHandlesOfDestroyedGraphTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.HandlesOfDestroyedGraphAreRefused",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphHandlesOfDestroyedGraphTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestNull(
		TEXT("AddPin rejects a null node"),
		UGraphLayoutLibrary::AddPin(nullptr, FVector2D::ZeroVector, EFormatterPinDirection::In)
	);
	UGraphLayoutLibrary::Connect(nullptr, nullptr);
	UGraphLayoutLibrary::ApplySettings(nullptr, FGraphFormatterSettings());

	UFormatterGraph* Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Horizontal);
	UFormatterNode* Source = UGraphLayoutLibrary::AddNode(Graph, FVector2D(0.0, 0.0), LifetimeNodeSize);
	UFormatterNode* Target = UGraphLayoutLibrary::AddNode(Graph, FVector2D(300.0, 0.0), LifetimeNodeSize);
	UFormatterPin* Out = UGraphLayoutLibrary::AddPin(Source, FVector2D(120.0, 30.0), EFormatterPinDirection::Out);
	UFormatterPin* In = UGraphLayoutLibrary::AddPin(Target, FVector2D(0.0, 30.0), EFormatterPinDirection::In);
	UGraphLayoutLibrary::DestroyGraph(Graph);

	TestNull(
		TEXT("AddPin rejects a node of a destroyed graph"),
		UGraphLayoutLibrary::AddPin(Source, FVector2D::ZeroVector, EFormatterPinDirection::Out)
	);
	UGraphLayoutLibrary::Connect(Out, In);
	UGraphLayoutLibrary::ApplySettings(Graph, FGraphFormatterSettings());
	TestEqual(TEXT("a destroyed graph still has no bounds"), UGraphLayoutLibrary::GetBoundMap(Graph).Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphVerticalComponentsTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.VerticalComponentsSitSideBySide",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphVerticalComponentsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UFormatterGraph* Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Vertical);
	const auto AddPair = [Graph](const double X)
	{
		UFormatterNode* Top = UGraphLayoutLibrary::AddNode(Graph, FVector2D(X, 0.0), LifetimeNodeSize);
		UFormatterNode* Bottom = UGraphLayoutLibrary::AddNode(Graph, FVector2D(X, 200.0), LifetimeNodeSize);
		UGraphLayoutLibrary::Connect(
			UGraphLayoutLibrary::AddPin(Top, FVector2D(60.0, 60.0), EFormatterPinDirection::Out),
			UGraphLayoutLibrary::AddPin(Bottom, FVector2D(60.0, 0.0), EFormatterPinDirection::In)
		);
		return TPair<UFormatterNode*, UFormatterNode*>(Top, Bottom);
	};
	const TPair<UFormatterNode*, UFormatterNode*> First = AddPair(0.0);
	const TPair<UFormatterNode*, UFormatterNode*> Second = AddPair(400.0);
	UGraphLayoutLibrary::Format(Graph);

	const TMap<UFormatterNode*, FBox2D> Bounds = UGraphLayoutLibrary::GetBoundMap(Graph);
	if (!TestEqual(TEXT("every node has a bound"), Bounds.Num(), 4)) { return false; }
	const FBox2D FirstBox = Bounds.FindRef(First.Key) + Bounds.FindRef(First.Value);
	const FBox2D SecondBox = Bounds.FindRef(Second.Key) + Bounds.FindRef(Second.Value);
	TestTrue(TEXT("the second component is right of the first"), SecondBox.Min.X >= FirstBox.Max.X);
	TestTrue(TEXT("the components share rows"), SecondBox.Min.Y < FirstBox.Max.Y);

	const FBox2D Before = UGraphLayoutLibrary::GetTotalBound(Graph);
	const FVector2D Shift(100.0, 50.0);
	UGraphLayoutLibrary::ShiftBy(Graph, Shift);
	const FBox2D After = UGraphLayoutLibrary::GetTotalBound(Graph);
	TestTrue(
		TEXT("shifting moves the total bound"), After.Min.Equals(Before.Min + Shift) && After.Max.Equals(Before.Max + Shift)
	);
	UGraphLayoutLibrary::DestroyGraph(Graph);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphDisconnectedOffsetTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.DisconnectedOffsetMovesEveryComponent",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphDisconnectedOffsetTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UFormatterGraph* Graph = UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Horizontal);
	for (const double Y : { 0.0, 300.0 })
	{
		UFormatterNode* Source = UGraphLayoutLibrary::AddNode(Graph, FVector2D(0.0, Y), LifetimeNodeSize);
		UFormatterNode* Sink = UGraphLayoutLibrary::AddNode(Graph, FVector2D(300.0, Y), LifetimeNodeSize);
		UGraphLayoutLibrary::Connect(
			UGraphLayoutLibrary::AddPin(Source, FVector2D(120.0, 30.0), EFormatterPinDirection::Out),
			UGraphLayoutLibrary::AddPin(Sink, FVector2D(0.0, 30.0), EFormatterPinDirection::In)
		);
	}
	UGraphLayoutLibrary::Format(Graph);
	const TMap<UFormatterNode*, FBox2D> Before = UGraphLayoutLibrary::GetBoundMap(Graph);
	const FBox2D TotalBefore = UGraphLayoutLibrary::GetTotalBound(Graph);

	const FVector2D Shift(70.0, -30.0);
	UGraphLayoutLibrary::ShiftBy(Graph, Shift);
	const TMap<UFormatterNode*, FBox2D> After = UGraphLayoutLibrary::GetBoundMap(Graph);
	TestEqual(TEXT("both components keep every node"), After.Num(), 4);
	for (const TPair<UFormatterNode*, FBox2D>& Bound : Before)
	{
		const FBox2D* Moved = After.Find(Bound.Key);
		if (!TestNotNull(TEXT("a node keeps its bound after the shift"), Moved)) { continue; }
		TestShiftedBound(*this, TEXT("every node moves by the shift"), *Moved, Bound.Value.ShiftBy(Shift));
	}
	TestShiftedBound(
		*this,
		TEXT("the aggregate bound moves by the shift"),
		UGraphLayoutLibrary::GetTotalBound(Graph),
		TotalBefore.ShiftBy(Shift)
	);
	UGraphLayoutLibrary::DestroyGraph(Graph);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphVerticalReformatTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.VerticalChainsKeepDirectionThroughShiftAndReformat",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphVerticalReformatTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FVerticalPairs Fixture = MakeVerticalPairs();
	UGraphLayoutLibrary::Format(Fixture.Graph);
	TestVerticalPairs(*this, Fixture, TEXT("first Format"));
	UGraphLayoutLibrary::ShiftBy(Fixture.Graph, FVector2D(250.0, 175.0));
	TestVerticalPairs(*this, Fixture, TEXT("after ShiftBy"));
	UGraphLayoutLibrary::Format(Fixture.Graph);
	TestVerticalPairs(*this, Fixture, TEXT("second Format"));
	UGraphLayoutLibrary::DestroyGraph(Fixture.Graph);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FFormatterGraphGarbageCollectionTest,
	"Project.Unit Tests.GraphFormatter.Lifetime.BoundMapSurvivesGarbageCollection",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FFormatterGraphGarbageCollectionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const TStrongObjectPtr<UFormatterGraph> Graph(UGraphLayoutLibrary::CreateGraph(EFormatterLayoutDirection::Horizontal));
	UFormatterNode* Source = UGraphLayoutLibrary::AddNode(Graph.Get(), FVector2D(0.0, 0.0), LifetimeNodeSize);
	UFormatterNode* Sink = UGraphLayoutLibrary::AddNode(Graph.Get(), FVector2D(300.0, 0.0), LifetimeNodeSize);
	UGraphLayoutLibrary::Connect(
		UGraphLayoutLibrary::AddPin(Source, FVector2D(120.0, 30.0), EFormatterPinDirection::Out),
		UGraphLayoutLibrary::AddPin(Sink, FVector2D(0.0, 30.0), EFormatterPinDirection::In)
	);
	UGraphLayoutLibrary::Format(Graph.Get());
	const TWeakObjectPtr<UFormatterNode> WeakSource(Source);
	const TWeakObjectPtr<UFormatterNode> WeakSink(Sink);

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	if (!TestTrue(TEXT("the graph keeps its node wrappers alive"), WeakSource.IsValid() && WeakSink.IsValid()))
	{
		UGraphLayoutLibrary::DestroyGraph(Graph.Get());
		return true;
	}
	const TMap<UFormatterNode*, FBox2D> Bounds = UGraphLayoutLibrary::GetBoundMap(Graph.Get());
	TestEqual(TEXT("every node still has a bound"), Bounds.Num(), 2);
	TestTrue(
		TEXT("the bounds belong to the live wrappers"), Bounds.Contains(WeakSource.Get()) && Bounds.Contains(WeakSink.Get())
	);
	for (const TPair<UFormatterNode*, FBox2D>& Bound : Bounds)
	{
		TestTrue(TEXT("every key is a live node wrapper"), IsValid(Bound.Key));
	}
	UGraphLayoutLibrary::DestroyGraph(Graph.Get());
	return true;
}
} // namespace GraphFormatter::Tests

#endif
