/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2LayoutCore.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "K2/K2ExecutionSpine.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"

namespace GraphFormatter::K2Layout::Tests
{
namespace
{
constexpr double PositionTolerance = 0.001;

enum class EPortPreference : uint8
{
	None,
	Preferred
};

enum class ENodePurity : uint8
{
	Impure,
	Pure
};

enum class EAlignmentPreference : uint8
{
	None,
	Preferred
};

enum class EDisplacementCheck : uint8
{
	Skip,
	Compare
};

enum class ECrossIslandDataEdge : uint8
{
	Omit,
	Add
};

FPortSnapshot MakePort(
	const TCHAR* Key,
	const EPortDirection Direction,
	const EPortKind Kind,
	const double OffsetY,
	const int32 SemanticOrder = 0,
	const EPortPreference Preference = EPortPreference::None
)
{
	FPortSnapshot Port;
	Port.Key = FPortKey{ FString{ Key } };
	Port.Direction = Direction;
	Port.Kind = Kind;
	Port.Offset = FVector2D{ 0.0, OffsetY };
	Port.SemanticOrder = SemanticOrder;
	Port.bPreferredExecutionPort = Preference == EPortPreference::Preferred;
	return Port;
}

FNodeSnapshot MakeNode(
	const TCHAR* Key, const ENodePurity Purity = ENodePurity::Impure, const FVector2D Size = FVector2D{ 128.0, 80.0 }
)
{
	FNodeSnapshot Node;
	Node.Key = FNodeKey{ FString{ Key } };
	Node.Size = Size;
	Node.bIsPure = Purity == ENodePurity::Pure;
	return Node;
}

FNodeSnapshot WithOriginalPosition(FNodeSnapshot Node, const FVector2D Position)
{
	Node.OriginalPosition = Position;
	Node.bHasOriginalPosition = true;
	return Node;
}

FNodeSnapshot MakeExecutionNode(
	const TCHAR* Key, const double InputY = 32.0, const double OutputY = 32.0, const FVector2D Size = FVector2D{ 128.0, 80.0 }
)
{
	FNodeSnapshot Node = MakeNode(Key, ENodePurity::Impure, Size);
	Node.Ports.Add(
		MakePort(TEXT("ExecIn"), EPortDirection::Input, EPortKind::Execution, InputY, 0, EPortPreference::Preferred)
	);
	Node.Ports.Add(
		MakePort(TEXT("ExecOut"), EPortDirection::Output, EPortKind::Execution, OutputY, 0, EPortPreference::Preferred)
	);
	return Node;
}

FNodeSnapshot MakePureProvider(const TCHAR* Key, const double OutputY = 24.0, const FVector2D Size = FVector2D{ 96.0, 64.0 })
{
	FNodeSnapshot Node = MakeNode(Key, ENodePurity::Pure, Size);
	Node.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, OutputY));
	return Node;
}

FExecutionEdgeSnapshot MakeExecutionEdge(
	const TCHAR* Key,
	const TCHAR* SourceNode,
	const TCHAR* SourcePort,
	const TCHAR* TargetNode,
	const TCHAR* TargetPort,
	const int32 BranchOrder = INDEX_NONE,
	const EAlignmentPreference Alignment = EAlignmentPreference::Preferred
)
{
	FExecutionEdgeSnapshot Edge;
	Edge.Key = FEdgeKey{ FString{ Key } };
	Edge.Source = FPortReference{ FNodeKey{ FString{ SourceNode } }, FPortKey{ FString{ SourcePort } } };
	Edge.Target = FPortReference{ FNodeKey{ FString{ TargetNode } }, FPortKey{ FString{ TargetPort } } };
	Edge.BranchOrder = BranchOrder;
	Edge.bPreferredAlignment = Alignment == EAlignmentPreference::Preferred;
	return Edge;
}

FDataEdgeSnapshot MakeDataEdge(
	const TCHAR* Key, const TCHAR* SourceNode, const TCHAR* SourcePort, const TCHAR* TargetNode, const TCHAR* TargetPort
)
{
	FDataEdgeSnapshot Edge;
	Edge.Key = FEdgeKey{ FString{ Key } };
	Edge.Source = FPortReference{ FNodeKey{ FString{ SourceNode } }, FPortKey{ FString{ SourcePort } } };
	Edge.Target = FPortReference{ FNodeKey{ FString{ TargetNode } }, FPortKey{ FString{ TargetPort } } };
	return Edge;
}

const FPlannedNodePosition* FindPlannedNode(const FLayoutPlan& Plan, const TCHAR* Key)
{
	return Plan.Nodes.FindByPredicate([Key](const FPlannedNodePosition& Node)
									  { return Node.Node.Value.Equals(Key, ESearchCase::CaseSensitive); });
}

const FNodeSnapshot* FindSnapshotNode(const FGraphSnapshot& Snapshot, const TCHAR* Key)
{
	return Snapshot.Nodes.FindByPredicate([Key](const FNodeSnapshot& Node)
										  { return Node.Key.Value.Equals(Key, ESearchCase::CaseSensitive); });
}

const FPlannedEdgeRoute* FindPlannedRoute(const FLayoutPlan& Plan, const FString& Key)
{
	return Plan.ExecutionRoutes.FindByPredicate([&Key](const FPlannedEdgeRoute& Route)
												{ return Route.Edge.Value.Equals(Key, ESearchCase::CaseSensitive); });
}

FGraphSnapshot UsePlanAsAuthoredSnapshot(const FGraphSnapshot& Snapshot, const FLayoutPlan& Plan);

bool NearlyEqual(const FVector2D& A, const FVector2D& B) { return A.Equals(B, PositionTolerance); }

bool IsFinite(const FVector2D& Value) { return FMath::IsFinite(Value.X) && FMath::IsFinite(Value.Y); }

bool IsOnGrid(const double Value, const double Grid)
{
	if (Grid <= 0.0) { return true; }
	return FMath::IsNearlyEqual(Value / Grid, FMath::RoundToDouble(Value / Grid), PositionTolerance);
}

struct FTestRect
{
	double Left{ 0.0 };
	double Top{ 0.0 };
	double Right{ 0.0 };
	double Bottom{ 0.0 };
};

FTestRect MakeRect(const FPlannedNodePosition& Node, const FNodeSnapshot& SnapshotNode)
{
	return FTestRect{
		Node.Position.X,
		Node.Position.Y,
		Node.Position.X + SnapshotNode.Size.X,
		Node.Position.Y + SnapshotNode.Size.Y,
	};
}

bool Overlaps(const FTestRect& A, const FTestRect& B)
{
	return A.Left < B.Right - PositionTolerance && A.Right > B.Left + PositionTolerance
		&& A.Top < B.Bottom - PositionTolerance && A.Bottom > B.Top + PositionTolerance;
}

bool TestAllNodePairsDoNotOverlap(
	FAutomationTestBase& Test, const FString& Context, const FGraphSnapshot& Snapshot, const FLayoutPlan& Plan
)
{
	bool bNoOverlaps = true;
	for (int32 LeftIndex = 0; LeftIndex < Plan.Nodes.Num(); ++LeftIndex)
	{
		const FPlannedNodePosition& Left = Plan.Nodes[LeftIndex];
		const FNodeSnapshot* LeftSnapshot = FindSnapshotNode(Snapshot, *Left.Node.Value);
		if (LeftSnapshot == nullptr)
		{
			Test.AddError(*FString::Printf(TEXT("%s: missing snapshot node '%s'"), *Context, *Left.Node.Value));
			bNoOverlaps = false;
			continue;
		}

		for (int32 RightIndex = LeftIndex + 1; RightIndex < Plan.Nodes.Num(); ++RightIndex)
		{
			const FPlannedNodePosition& Right = Plan.Nodes[RightIndex];
			const FNodeSnapshot* RightSnapshot = FindSnapshotNode(Snapshot, *Right.Node.Value);
			if (RightSnapshot == nullptr)
			{
				Test.AddError(*FString::Printf(TEXT("%s: missing snapshot node '%s'"), *Context, *Right.Node.Value));
				bNoOverlaps = false;
				continue;
			}

			const bool bOverlaps = Overlaps(MakeRect(Left, *LeftSnapshot), MakeRect(Right, *RightSnapshot));
			Test.TestFalse(
				*FString::Printf(TEXT("%s: nodes '%s' and '%s' do not overlap"), *Context, *Left.Node.Value, *Right.Node.Value),
				bOverlaps
			);
			bNoOverlaps &= !bOverlaps;
		}
	}
	return bNoOverlaps;
}

bool PlansMatch(
	FAutomationTestBase& Test,
	const FString& Context,
	const FLayoutPlan& Expected,
	const FLayoutPlan& Actual,
	const EDisplacementCheck DisplacementCheck = EDisplacementCheck::Compare
)
{
	bool bMatches = true;
	const auto Describe = [&Context](const FString& Detail)
	{ return FString::Printf(TEXT("%s: %s"), *Context, *Detail); };

	bMatches &= Test.TestTrue(*Describe(TEXT("node counts match")), Expected.Nodes.Num() == Actual.Nodes.Num());
	for (const FPlannedNodePosition& ExpectedNode : Expected.Nodes)
	{
		const FPlannedNodePosition* ActualNode = FindPlannedNode(Actual, *ExpectedNode.Node.Value);
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("node '%s' exists"), *ExpectedNode.Node.Value)), ActualNode != nullptr
		);
		if (ActualNode == nullptr) { continue; }
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("node '%s' position matches"), *ExpectedNode.Node.Value)),
			NearlyEqual(ExpectedNode.Position, ActualNode->Position)
		);
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("node '%s' component matches"), *ExpectedNode.Node.Value)),
			ExpectedNode.ComponentIndex == ActualNode->ComponentIndex
		);
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("node '%s' rank matches"), *ExpectedNode.Node.Value)),
			ExpectedNode.ExecutionRank == ActualNode->ExecutionRank
		);
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("node '%s' order matches"), *ExpectedNode.Node.Value)),
			ExpectedNode.OrderInRank == ActualNode->OrderInRank
		);
	}

	bMatches &= Test.TestTrue(
		*Describe(TEXT("route counts match")), Expected.ExecutionRoutes.Num() == Actual.ExecutionRoutes.Num()
	);
	for (const FPlannedEdgeRoute& ExpectedRoute : Expected.ExecutionRoutes)
	{
		const FPlannedEdgeRoute* ActualRoute = FindPlannedRoute(Actual, ExpectedRoute.Edge.Value);
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("route '%s' exists"), *ExpectedRoute.Edge.Value)), ActualRoute != nullptr
		);
		if (ActualRoute == nullptr) { continue; }
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("route '%s' waypoint count matches"), *ExpectedRoute.Edge.Value)),
			ExpectedRoute.Waypoints.Num() == ActualRoute->Waypoints.Num()
		);
		const int32 CommonWaypointCount = FMath::Min(ExpectedRoute.Waypoints.Num(), ActualRoute->Waypoints.Num());
		for (int32 WaypointIndex = 0; WaypointIndex < CommonWaypointCount; ++WaypointIndex)
		{
			bMatches &= Test.TestTrue(
				*Describe(FString::Printf(TEXT("route '%s' waypoint %d matches"), *ExpectedRoute.Edge.Value, WaypointIndex)),
				NearlyEqual(ExpectedRoute.Waypoints[WaypointIndex], ActualRoute->Waypoints[WaypointIndex])
			);
		}
	}

	bMatches &=
		Test.TestTrue(*Describe(TEXT("diagnostic counts match")), Expected.Diagnostics.Num() == Actual.Diagnostics.Num());
	const int32 CommonDiagnosticCount = FMath::Min(Expected.Diagnostics.Num(), Actual.Diagnostics.Num());
	for (int32 DiagnosticIndex = 0; DiagnosticIndex < CommonDiagnosticCount; ++DiagnosticIndex)
	{
		const FLayoutDiagnostic& ExpectedDiagnostic = Expected.Diagnostics[DiagnosticIndex];
		const FLayoutDiagnostic& ActualDiagnostic = Actual.Diagnostics[DiagnosticIndex];
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("diagnostic %d severity matches"), DiagnosticIndex)),
			ExpectedDiagnostic.Severity == ActualDiagnostic.Severity
		);
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("diagnostic %d code matches"), DiagnosticIndex)),
			ExpectedDiagnostic.Code == ActualDiagnostic.Code
		);
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("diagnostic %d subject matches"), DiagnosticIndex)),
			ExpectedDiagnostic.SubjectKey == ActualDiagnostic.SubjectKey
		);
		bMatches &= Test.TestTrue(
			*Describe(FString::Printf(TEXT("diagnostic %d message matches"), DiagnosticIndex)),
			ExpectedDiagnostic.Message == ActualDiagnostic.Message
		);
	}

	const FLayoutStatistics& ExpectedStats = Expected.Statistics;
	const FLayoutStatistics& ActualStats = Actual.Statistics;
	bMatches &= Test.TestTrue(
		*Describe(TEXT("accepted node count matches")), ExpectedStats.AcceptedNodeCount == ActualStats.AcceptedNodeCount
	);
	bMatches &= Test.TestTrue(
		*Describe(TEXT("accepted execution edge count matches")),
		ExpectedStats.AcceptedExecutionEdgeCount == ActualStats.AcceptedExecutionEdgeCount
	);
	bMatches &= Test.TestTrue(
		*Describe(TEXT("accepted data edge count matches")),
		ExpectedStats.AcceptedDataEdgeCount == ActualStats.AcceptedDataEdgeCount
	);
	bMatches &= Test.TestTrue(
		*Describe(TEXT("component count matches")), ExpectedStats.ComponentCount == ActualStats.ComponentCount
	);
	bMatches &= Test.TestTrue(
		*Describe(TEXT("condensed cycle count matches")),
		ExpectedStats.CondensedExecutionCycleCount == ActualStats.CondensedExecutionCycleCount
	);
	bMatches &= Test.TestTrue(
		*Describe(TEXT("virtual node count matches")), ExpectedStats.VirtualNodeCount == ActualStats.VirtualNodeCount
	);
	bMatches &= Test.TestTrue(
		*Describe(TEXT("initial crossing count matches")),
		ExpectedStats.InitialExecutionCrossings == ActualStats.InitialExecutionCrossings
	);
	bMatches &= Test.TestTrue(
		*Describe(TEXT("final crossing count matches")),
		ExpectedStats.FinalExecutionCrossings == ActualStats.FinalExecutionCrossings
	);
	bMatches &= Test.TestTrue(
		*Describe(TEXT("authored component count matches")),
		ExpectedStats.AuthoredComponentCount == ActualStats.AuthoredComponentCount
	);
	if (DisplacementCheck == EDisplacementCheck::Compare)
	{
		bMatches &= Test.TestTrue(
			*Describe(TEXT("total node displacement matches")),
			FMath::IsNearlyEqual(ExpectedStats.TotalNodeDisplacement, ActualStats.TotalNodeDisplacement, PositionTolerance)
		);
	}
	return bMatches;
}

template<typename ElementType>
void ReverseInsertionOrder(TArray<ElementType>& Values)
{
	for (int32 Left = 0, Right = Values.Num() - 1; Left < Right; ++Left, --Right)
	{
		Values.Swap(Left, Right);
	}
}

template<typename ElementType>
void DeterministicShuffle(TArray<ElementType>& Values, uint32& State)
{
	for (int32 Index = Values.Num() - 1; Index > 0; --Index)
	{
		State = State * 1664525U + 1013904223U;
		Values.Swap(Index, static_cast<int32>(State % static_cast<uint32>(Index + 1)));
	}
}

void ReverseSnapshotInsertion(FGraphSnapshot& Snapshot)
{
	for (FNodeSnapshot& Node : Snapshot.Nodes)
	{
		ReverseInsertionOrder(Node.Ports);
	}
	ReverseInsertionOrder(Snapshot.Nodes);
	ReverseInsertionOrder(Snapshot.ExecutionEdges);
	ReverseInsertionOrder(Snapshot.DataEdges);
}

void ShuffleSnapshotInsertion(FGraphSnapshot& Snapshot, const uint32 Seed)
{
	uint32 State = Seed;
	for (FNodeSnapshot& Node : Snapshot.Nodes)
	{
		DeterministicShuffle(Node.Ports, State);
	}
	DeterministicShuffle(Snapshot.Nodes, State);
	DeterministicShuffle(Snapshot.ExecutionEdges, State);
	DeterministicShuffle(Snapshot.DataEdges, State);
}

FGraphSnapshot MakeDeterminismGraph()
{
	FGraphSnapshot Snapshot;

	FNodeSnapshot Entry = MakeNode(TEXT("Entry"));
	Entry.Ports.Add(MakePort(TEXT("ExecIn"), EPortDirection::Input, EPortKind::Execution, 32.0));
	Entry.Ports.Add(
		MakePort(TEXT("Then0"), EPortDirection::Output, EPortKind::Execution, 30.0, 0, EPortPreference::Preferred)
	);
	Entry.Ports.Add(MakePort(TEXT("Then1"), EPortDirection::Output, EPortKind::Execution, 58.0, 1));
	Snapshot.Nodes.Add(MoveTemp(Entry));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("Alpha"), 28.0, 42.0));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("Beta"), 28.0, 48.0));

	FNodeSnapshot Merge = MakeExecutionNode(TEXT("Merge"), 36.0, 44.0, FVector2D{ 144.0, 96.0 });
	Merge.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 72.0, 0));
	Snapshot.Nodes.Add(MoveTemp(Merge));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("Exit"), 32.0, 32.0));
	Snapshot.Nodes.Add(MakePureProvider(TEXT("Provider")));

	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("EntryToAlpha"), TEXT("Entry"), TEXT("Then0"), TEXT("Alpha"), TEXT("ExecIn"), 0)
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("EntryToBeta"), TEXT("Entry"), TEXT("Then1"), TEXT("Beta"), TEXT("ExecIn"), 1)
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("AlphaToMerge"), TEXT("Alpha"), TEXT("ExecOut"), TEXT("Merge"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("BetaToMerge"), TEXT("Beta"), TEXT("ExecOut"), TEXT("Merge"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("MergeToExit"), TEXT("Merge"), TEXT("ExecOut"), TEXT("Exit"), TEXT("ExecIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("ProviderToMerge"), TEXT("Provider"), TEXT("ValueOut"), TEXT("Merge"), TEXT("ValueIn"))
	);
	return Snapshot;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutKeyCaseTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Keys.CaseSensitiveLikeTheirHash",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutKeyCaseTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestFalse(TEXT("node keys N and n differ"), FNodeKey(TEXT("N")) == FNodeKey(TEXT("n")));
	TestFalse(TEXT("port keys N and n differ"), FPortKey(TEXT("N")) == FPortKey(TEXT("n")));
	TestFalse(TEXT("edge keys N and n differ"), FEdgeKey(TEXT("N")) == FEdgeKey(TEXT("n")));
	TestTrue(TEXT("equal node keys match"), FNodeKey(TEXT("N")) == FNodeKey(TEXT("N")));
	const TSet<FNodeKey> Keys = { FNodeKey(TEXT("N")), FNodeKey(TEXT("n")) };
	TestEqual(TEXT("a set keeps both keys"), Keys.Num(), 2);
	TestTrue(TEXT("the set finds the lower-case key"), Keys.Contains(FNodeKey(TEXT("n"))));
	return true;
}

template<typename FKey>
void TestKeyCaseVariants(FAutomationTestBase& Test, const TCHAR* KeyName)
{
	const TArray<FString> Variants = { TEXT("Key"), TEXT("key"), TEXT("KEY"), TEXT("kEy") };
	TSet<FKey> Set;
	TMap<FKey, int32> Map;
	for (int32 Index = 0; Index < Variants.Num(); ++Index)
	{
		Set.Add(FKey(Variants[Index]));
		Map.Add(FKey(Variants[Index]), Index);
	}
	Test.TestEqual(*FString::Printf(TEXT("%s: a set keeps every case variant"), KeyName), Set.Num(), Variants.Num());
	Test.TestEqual(*FString::Printf(TEXT("%s: a map keeps every case variant"), KeyName), Map.Num(), Variants.Num());
	for (int32 Index = 0; Index < Variants.Num(); ++Index)
	{
		const int32* Found = Map.Find(FKey(Variants[Index]));
		Test.TestTrue(
			*FString::Printf(TEXT("%s: the map finds '%s' under its own value"), KeyName, *Variants[Index]),
			Found != nullptr && *Found == Index
		);
	}
	Test.TestFalse(
		*FString::Printf(TEXT("%s: the set does not find an unseen case variant"), KeyName),
		Set.Contains(FKey(FString(TEXT("KeY"))))
	);
}

template<typename FKey>
void TestKeyOrderMatchesEquality(FAutomationTestBase& Test, const TCHAR* KeyName)
{
	const TArray<FString> Values = { TEXT(""),   TEXT("a"),  TEXT("A"),  TEXT("b"), TEXT("B"),
									 TEXT("ab"), TEXT("aB"), TEXT("Ab"), TEXT("a") };
	for (const FString& Left : Values)
	{
		for (const FString& Right : Values)
		{
			const FKey A(Left);
			const FKey B(Right);
			const bool bEquivalent = !(A < B) && !(B < A);
			const FString Pair = FString::Printf(TEXT("%s: '%s' and '%s'"), KeyName, *Left, *Right);
			if (bEquivalent != (A == B)) { Test.AddError(Pair + TEXT(" order disagrees with equality")); }
			if (A == B && GetTypeHash(A) != GetTypeHash(B))
			{
				Test.AddError(Pair + TEXT(" are equal but hash differently"));
			}
			if (A < B && B < A) { Test.AddError(Pair + TEXT(" are each less than the other")); }
			for (const FString& Third : Values)
			{
				const FKey C(Third);
				if (A < B && B < C && !(A < C))
				{
					Test.AddError(Pair + FString::Printf(TEXT(" and '%s' break transitivity"), *Third));
				}
			}
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutKeyCaseVariantsTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Keys.CaseVariantsStayDistinctAndOrderMatchesEquality",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutKeyCaseVariantsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestKeyCaseVariants<FNodeKey>(*this, TEXT("node key"));
	TestKeyCaseVariants<FPortKey>(*this, TEXT("port key"));
	TestKeyCaseVariants<FEdgeKey>(*this, TEXT("edge key"));
	TestKeyOrderMatchesEquality<FNodeKey>(*this, TEXT("node key"));
	TestKeyOrderMatchesEquality<FPortKey>(*this, TEXT("port key"));
	TestKeyOrderMatchesEquality<FEdgeKey>(*this, TEXT("edge key"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutAuthoredPlacementOrderTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Ordering.AuthoredPlacementIsPositionedThenYThenXThenKey",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutAuthoredPlacementOrderTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const auto KeyOf = [](const FNodeSnapshot& Node) -> const FString& { return Node.Key.Value; };
	TArray<FNodeSnapshot> Nodes;
	Nodes.Add(MakeNode(TEXT("Unpositioned")));
	Nodes.Add(WithOriginalPosition(MakeNode(TEXT("LowRight")), FVector2D{ 300.0, 200.0 }));
	Nodes.Add(WithOriginalPosition(MakeNode(TEXT("zTie")), FVector2D{ 100.0, 200.0 }));
	Nodes.Add(MakeNode(TEXT("AUnpositioned")));
	Nodes.Add(WithOriginalPosition(MakeNode(TEXT("bTie")), FVector2D{ 500.0, 500.0 }));
	Nodes.Add(WithOriginalPosition(MakeNode(TEXT("LowLeft")), FVector2D{ 100.0, 200.0 }));
	Nodes.Add(WithOriginalPosition(MakeNode(TEXT("BTie")), FVector2D{ 500.0, 500.0 }));
	Nodes.Add(WithOriginalPosition(MakeNode(TEXT("High")), FVector2D{ 900.0, -50.0 }));
	for (const FNodeSnapshot& Node : Nodes)
	{
		TestFalse(
			*FString::Printf(TEXT("'%s' is not placed before itself"), *Node.Key.Value),
			AuthoredPlacementLess(Node, Node, KeyOf)
		);
	}
	Nodes.Sort([&KeyOf](const FNodeSnapshot& A, const FNodeSnapshot& B) { return AuthoredPlacementLess(A, B, KeyOf); });
	FString Order;
	for (const FNodeSnapshot& Node : Nodes)
	{
		Order += Node.Key.Value + TEXT(" ");
	}
	TestEqual(
		TEXT("positioned nodes come first by Y, then X, then case-sensitive key; unpositioned nodes follow by key"),
		Order.TrimEnd(),
		FString(TEXT("High LowLeft zTie LowRight BTie bTie AUnpositioned Unpositioned"))
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutProviderTieTransitiveTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Providers.TieOrderIsTransitiveWithUnpositionedProvider",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutProviderTieTransitiveTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FProviderTieKey A{ TEXT("A"), TOptional<double>(100.0) };
	const FProviderTieKey B{ TEXT("B"), TOptional<double>() };
	const FProviderTieKey C{ TEXT("C"), TOptional<double>(0.0) };
	const bool bAFirst = ProviderTieLess(A, B);
	const bool bBFirst = ProviderTieLess(B, C);
	const bool bCFirst = ProviderTieLess(C, A);
	AddInfo(
		FString::Printf(
			TEXT("A(Y 100) < B(no Y): %d, B < C(Y 0): %d, C < A: %d"), bAFirst ? 1 : 0, bBFirst ? 1 : 0, bCFirst ? 1 : 0
		)
	);
	TestFalse(TEXT("A before B, B before C and C before A never all hold"), bAFirst && bBFirst && bCFirst);
	if (bAFirst && bBFirst) { TestTrue(TEXT("A before B before C puts A before C"), ProviderTieLess(A, C)); }
	if (bBFirst && bCFirst) { TestTrue(TEXT("B before C before A puts B before A"), ProviderTieLess(B, A)); }
	if (bCFirst && bAFirst) { TestTrue(TEXT("C before A before B puts C before B"), ProviderTieLess(C, B)); }
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutShiftCycleTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Shifts.PositiveCycleKeepsBinderConstraintAndDropsTheClosingOne",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutShiftCycleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	constexpr double ShiftCell = 128.0;
	constexpr int32 Binder = 0;
	constexpr int32 Event = 1;
	const TArray<FShiftConstraint> Constraints = {
		{ Binder, Event,  ShiftCell },
		{ Event,  Binder, ShiftCell },
	};
	const FShiftSolution Solution = SolveShiftConstraints(Constraints, 2, ShiftCell);
	if (!TestEqual(TEXT("one shift per group"), Solution.Shifts.Num(), 2)) { return false; }
	AddInfo(
		FString::Printf(
			TEXT("binder shift %.0f, event shift %.0f, state %s"),
			Solution.Shifts[Binder],
			Solution.Shifts[Event],
			Solution.State == EShiftSolveState::Settled ? TEXT("Settled") : TEXT("NotSettled")
		)
	);
	TestTrue(TEXT("the solver settles once the cycle-closing constraint is dropped"), Solution.State == EShiftSolveState::Settled);
	TestTrue(
		TEXT("the binder-to-event constraint, which does not close the cycle, is satisfied"),
		Solution.Shifts[Event] + PositionTolerance >= Solution.Shifts[Binder] + ShiftCell
	);
	if (TestEqual(TEXT("exactly one constraint is dropped"), Solution.Dropped.Num(), 1))
	{
		TestEqual(TEXT("the dropped constraint is event-to-binder, index 1"), Solution.Dropped[0], 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutSpineUnlessShortTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Spine.FirstNotDeadEndUnlessShortFallsBackToLongest",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutSpineUnlessShortTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	using K2::EArmEnd;
	struct FCase
	{
		const TCHAR* Label;
		TArray<K2::FSpineArm> Arms;
		int32 Expected;
	};
	const FCase Cases[] = {
		{ TEXT("a short first arm falls back to the longest, not to a middle arm"),
         { { 2, EArmEnd::Continues }, { 5, EArmEnd::Continues }, { 8, EArmEnd::Continues } },
         2																																   },
		{ TEXT("a short first live arm after a dead end falls back to the longest"),
         { { 1, EArmEnd::DeadEnd }, { 2, EArmEnd::Continues }, { 5, EArmEnd::Continues }, { 9, EArmEnd::Continues } },
         3																																   },
		{ TEXT("a first arm half as long as the longest continues the main line"),
         { { 4, EArmEnd::Continues }, { 8, EArmEnd::Continues } },
         0																																   },
		{ TEXT("a leading dead end is skipped"),
         { { 1, EArmEnd::DeadEnd }, { 4, EArmEnd::Continues }, { 6, EArmEnd::Continues } },
         1																																   },
		{ TEXT("all dead ends keep the first output"),                               { { 1, EArmEnd::DeadEnd }, { 1, EArmEnd::DeadEnd } }, 0 },
	};
	for (const FCase& Case : Cases)
	{
		TestEqual(Case.Label, K2::ChooseFirstNotDeadEndUnlessShortArm(Case.Arms), Case.Expected);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutInsertionOrderDeterminismTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Determinism.InsertionOrder",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutInsertionOrderDeterminismTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot CanonicalSnapshot = MakeDeterminismGraph();
	const FLayoutPlan CanonicalPlan = BuildLayout(CanonicalSnapshot);
	TestFalse(TEXT("canonical graph is valid"), CanonicalPlan.HasErrors());

	FGraphSnapshot ReversedSnapshot = CanonicalSnapshot;
	ReverseSnapshotInsertion(ReversedSnapshot);
	const FLayoutPlan ReversedPlan = BuildLayout(ReversedSnapshot);
	PlansMatch(*this, TEXT("reversed insertion"), CanonicalPlan, ReversedPlan);

	for (uint32 Seed = 1; Seed <= 8; ++Seed)
	{
		FGraphSnapshot ShuffledSnapshot = CanonicalSnapshot;
		ShuffleSnapshotInsertion(ShuffledSnapshot, Seed * 0x9e3779b9U);
		const FLayoutPlan ShuffledPlan = BuildLayout(ShuffledSnapshot);
		PlansMatch(*this, FString::Printf(TEXT("shuffle seed %u"), Seed), CanonicalPlan, ShuffledPlan);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutCrossingInvariantTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Crossings.ExactCountAndMonotonicFinalOrder",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutCrossingInvariantTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("S0")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("S1")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("T0")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("T1")));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(TEXT("S0-T0"), TEXT("S0"), TEXT("ExecOut"), TEXT("T0"), TEXT("ExecIn")));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(TEXT("S0-T1"), TEXT("S0"), TEXT("ExecOut"), TEXT("T1"), TEXT("ExecIn")));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(TEXT("S1-T0"), TEXT("S1"), TEXT("ExecOut"), TEXT("T0"), TEXT("ExecIn")));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(TEXT("S1-T1"), TEXT("S1"), TEXT("ExecOut"), TEXT("T1"), TEXT("ExecIn")));

	const FLayoutPlan Plan = BuildLayout(Snapshot);
	TestFalse(TEXT("the crossing fixture is valid"), Plan.HasErrors());
	TestEqual(
		TEXT("Fenwick inversion counting matches the exact pairwise result"),
		Plan.Statistics.InitialExecutionCrossings,
		int64{ 1 }
	);
	TestTrue(
		TEXT("alignment and positioning never worsen the accepted crossing objective"),
		Plan.Statistics.FinalExecutionCrossings <= Plan.Statistics.InitialExecutionCrossings
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutDenseOrderingBudgetTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Crossings.DenseGraphUsesDeterministicWorkBudget",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutDenseOrderingBudgetTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	constexpr int32 NodesPerRank = 12;
	for (int32 Index = 0; Index < NodesPerRank; ++Index)
	{
		Snapshot.Nodes.Add(MakeExecutionNode(*FString::Printf(TEXT("S%02d"), Index)));
		Snapshot.Nodes.Add(MakeExecutionNode(*FString::Printf(TEXT("T%02d"), Index)));
	}
	for (int32 SourceIndex = 0; SourceIndex < NodesPerRank; ++SourceIndex)
	{
		for (int32 TargetIndex = 0; TargetIndex < NodesPerRank; ++TargetIndex)
		{
			const FString Source = FString::Printf(TEXT("S%02d"), SourceIndex);
			const FString Target = FString::Printf(TEXT("T%02d"), TargetIndex);
			const FString Edge = FString::Printf(TEXT("E%02d-%02d"), SourceIndex, TargetIndex);
			Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
				*Edge, *Source, TEXT("ExecOut"), *Target, TEXT("ExecIn"), INDEX_NONE, EAlignmentPreference::None
			));
		}
	}

	FLayoutSettings Settings;
	Settings.OrderingSweeps = 2;
	Settings.AdjacentSwapPasses = 8;
	Settings.AdjacentSwapEvaluationBudget = 3;
	const FLayoutPlan CanonicalPlan = BuildLayout(Snapshot, Settings);
	FGraphSnapshot ReversedSnapshot = Snapshot;
	ReverseSnapshotInsertion(ReversedSnapshot);
	const FLayoutPlan ReversedPlan = BuildLayout(ReversedSnapshot, Settings);
	TestFalse(TEXT("the dense fixture is valid"), CanonicalPlan.HasErrors());
	TestTrue(
		TEXT("dense ordering reports the deterministic interactive work cap"),
		CanonicalPlan.Diagnostics.ContainsByPredicate(
			[](const FLayoutDiagnostic& Diagnostic)
			{ return Diagnostic.Code == EDiagnosticCode::OrderingBudgetExhausted; }
		)
	);
	TestTrue(
		TEXT("the dense final order is crossing-monotonic"),
		CanonicalPlan.Statistics.FinalExecutionCrossings <= CanonicalPlan.Statistics.InitialExecutionCrossings
	);
	PlansMatch(*this, TEXT("dense reversed insertion"), CanonicalPlan, ReversedPlan);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutLinearExecutionTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Execution.LinearChainAlignment",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutLinearExecutionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("A"), 20.0, 52.0));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("B"), 20.0, 56.0));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("C"), 24.0, 40.0));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(TEXT("A-B"), TEXT("A"), TEXT("ExecOut"), TEXT("B"), TEXT("ExecIn")));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(TEXT("B-C"), TEXT("B"), TEXT("ExecOut"), TEXT("C"), TEXT("ExecIn")));

	const FLayoutPlan Plan = BuildLayout(Snapshot);
	TestFalse(TEXT("linear graph is valid"), Plan.HasErrors());
	const FPlannedNodePosition* A = FindPlannedNode(Plan, TEXT("A"));
	const FPlannedNodePosition* B = FindPlannedNode(Plan, TEXT("B"));
	const FPlannedNodePosition* C = FindPlannedNode(Plan, TEXT("C"));
	TestNotNull(TEXT("A was planned"), A);
	TestNotNull(TEXT("B was planned"), B);
	TestNotNull(TEXT("C was planned"), C);
	if (A == nullptr || B == nullptr || C == nullptr) { return false; }

	TestEqual(TEXT("A is rank zero"), A->ExecutionRank, 0);
	TestEqual(TEXT("B is rank one"), B->ExecutionRank, 1);
	TestEqual(TEXT("C is rank two"), C->ExecutionRank, 2);
	TestTrue(TEXT("execution ranks progress left-to-right from A to B"), A->Position.X < B->Position.X);
	TestTrue(TEXT("execution ranks progress left-to-right from B to C"), B->Position.X < C->Position.X);
	TestTrue(
		TEXT("A output aligns exactly with B input"),
		FMath::IsNearlyEqual(A->Position.Y + 52.0, B->Position.Y + 20.0, PositionTolerance)
	);
	TestTrue(
		TEXT("B output aligns exactly with C input"),
		FMath::IsNearlyEqual(B->Position.Y + 56.0, C->Position.Y + 24.0, PositionTolerance)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutSemanticBranchOrderTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Execution.SemanticBranchOrder",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutSemanticBranchOrderTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot Root = MakeNode(TEXT("Root"), ENodePurity::Impure, FVector2D{ 144.0, 96.0 });
	Root.Ports.Add(MakePort(TEXT("ExecIn"), EPortDirection::Input, EPortKind::Execution, 30.0));
	Root.Ports.Add(MakePort(TEXT("First"), EPortDirection::Output, EPortKind::Execution, 38.0, 0, EPortPreference::Preferred));
	Root.Ports.Add(MakePort(TEXT("Second"), EPortDirection::Output, EPortKind::Execution, 68.0, 1));
	Snapshot.Nodes.Add(MoveTemp(Root));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("FirstBranch"), 30.0, 42.0));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("SecondBranch"), 30.0, 42.0));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Root-First"), TEXT("Root"), TEXT("First"), TEXT("FirstBranch"), TEXT("ExecIn"), 0)
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Root-Second"), TEXT("Root"), TEXT("Second"), TEXT("SecondBranch"), TEXT("ExecIn"), 1)
	);

	FLayoutSettings Settings;
	Settings.VerticalSpacing = 96.0;
	Settings.BranchSpacing = 80.0;
	Settings.CollisionClearance = 32.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	TestFalse(TEXT("branch graph is valid"), Plan.HasErrors());
	const FPlannedNodePosition* First = FindPlannedNode(Plan, TEXT("FirstBranch"));
	const FPlannedNodePosition* Second = FindPlannedNode(Plan, TEXT("SecondBranch"));
	const FNodeSnapshot* FirstSnapshot = FindSnapshotNode(Snapshot, TEXT("FirstBranch"));
	const FNodeSnapshot* SecondSnapshot = FindSnapshotNode(Snapshot, TEXT("SecondBranch"));
	if (First == nullptr || Second == nullptr || FirstSnapshot == nullptr || SecondSnapshot == nullptr)
	{
		AddError(TEXT("branch result omitted a required node"));
		return false;
	}

	TestEqual(TEXT("branches share an execution rank"), First->ExecutionRank, Second->ExecutionRank);
	TestTrue(TEXT("semantic branch zero precedes branch one"), First->OrderInRank < Second->OrderInRank);
	TestTrue(TEXT("semantic branch zero is visually above branch one"), First->Position.Y < Second->Position.Y);
	TestFalse(
		TEXT("branch nodes do not overlap"), Overlaps(MakeRect(*First, *FirstSnapshot), MakeRect(*Second, *SecondSnapshot))
	);
	TestTrue(
		TEXT("branch nodes retain ordinary plus branch-specific vertical spacing"),
		First->Position.Y + FirstSnapshot->Size.Y + Settings.VerticalSpacing + Settings.BranchSpacing
			<= Second->Position.Y + PositionTolerance
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutScopedBranchSpacingTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Execution.ScopedBranchSpacing",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutScopedBranchSpacingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot BranchRoot = MakeNode(TEXT("BranchRoot"), ENodePurity::Impure, FVector2D{ 100.0, 60.0 });
	BranchRoot.Ports.Add(MakePort(TEXT("ExecIn"), EPortDirection::Input, EPortKind::Execution, 20.0));
	BranchRoot.Ports.Add(
		MakePort(TEXT("First"), EPortDirection::Output, EPortKind::Execution, 20.0, 0, EPortPreference::Preferred)
	);
	BranchRoot.Ports.Add(MakePort(TEXT("Second"), EPortDirection::Output, EPortKind::Execution, 40.0, 1));
	Snapshot.Nodes.Add(MoveTemp(BranchRoot));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("BranchFirst"), 20.0, 20.0, FVector2D{ 100.0, 60.0 }));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("BranchSecond"), 20.0, 20.0, FVector2D{ 100.0, 60.0 }));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Branch-First"), TEXT("BranchRoot"), TEXT("First"), TEXT("BranchFirst"), TEXT("ExecIn"), 0)
	);
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Branch-Second"), TEXT("BranchRoot"), TEXT("Second"), TEXT("BranchSecond"), TEXT("ExecIn"), 1
	));

	FNodeSnapshot OrdinarySourceA = MakeExecutionNode(TEXT("OrdinarySourceA"), 20.0, 20.0, FVector2D{ 100.0, 60.0 });
	OrdinarySourceA.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 44.0));
	Snapshot.Nodes.Add(MoveTemp(OrdinarySourceA));
	FNodeSnapshot OrdinarySourceB = MakeExecutionNode(TEXT("OrdinarySourceB"), 20.0, 20.0, FVector2D{ 100.0, 60.0 });
	OrdinarySourceB.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 44.0));
	Snapshot.Nodes.Add(MoveTemp(OrdinarySourceB));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("OrdinaryTargetA"), 20.0, 20.0, FVector2D{ 100.0, 60.0 }));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("OrdinaryTargetB"), 20.0, 20.0, FVector2D{ 100.0, 60.0 }));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("OrdinaryMerge"), 20.0, 20.0, FVector2D{ 100.0, 60.0 }));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Ordinary-A"), TEXT("OrdinarySourceA"), TEXT("ExecOut"), TEXT("OrdinaryTargetA"), TEXT("ExecIn")
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Ordinary-B"), TEXT("OrdinarySourceB"), TEXT("ExecOut"), TEXT("OrdinaryTargetB"), TEXT("ExecIn")
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Ordinary-A-Merge"), TEXT("OrdinaryTargetA"), TEXT("ExecOut"), TEXT("OrdinaryMerge"), TEXT("ExecIn")
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Ordinary-B-Merge"), TEXT("OrdinaryTargetB"), TEXT("ExecOut"), TEXT("OrdinaryMerge"), TEXT("ExecIn")
	));

	FLayoutSettings Settings;
	Settings.GridPolicy = EGridPolicy::None;
	Settings.VerticalSpacing = 30.0;
	Settings.BranchSpacing = 70.0;
	Settings.CollisionClearance = 0.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	TestFalse(TEXT("scoped branch-spacing graph is valid"), Plan.HasErrors());
	const FPlannedNodePosition* BranchFirst = FindPlannedNode(Plan, TEXT("BranchFirst"));
	const FPlannedNodePosition* BranchSecond = FindPlannedNode(Plan, TEXT("BranchSecond"));
	const FPlannedNodePosition* OrdinaryTargetA = FindPlannedNode(Plan, TEXT("OrdinaryTargetA"));
	const FPlannedNodePosition* OrdinaryTargetB = FindPlannedNode(Plan, TEXT("OrdinaryTargetB"));
	if (BranchFirst == nullptr || BranchSecond == nullptr || OrdinaryTargetA == nullptr || OrdinaryTargetB == nullptr)
	{
		AddError(TEXT("scoped branch-spacing result omitted a required node"));
		return false;
	}

	const double BranchGap = BranchSecond->Position.Y - (BranchFirst->Position.Y + 60.0);
	const double OrdinaryGap = OrdinaryTargetB->Position.Y - (OrdinaryTargetA->Position.Y + 60.0);
	TestTrue(
		TEXT("sibling branches receive ordinary plus branch-specific spacing"),
		FMath::IsNearlyEqual(BranchGap, Settings.VerticalSpacing + Settings.BranchSpacing, PositionTolerance)
	);
	TestTrue(
		TEXT("unrelated same-rank nodes receive only ordinary vertical spacing"),
		FMath::IsNearlyEqual(OrdinaryGap, Settings.VerticalSpacing, PositionTolerance)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutExecutionCycleTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Execution.CycleCondensation",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutExecutionCycleTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("CycleA")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("CycleB")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("CycleC")));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("CycleA-B"), TEXT("CycleA"), TEXT("ExecOut"), TEXT("CycleB"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("CycleB-C"), TEXT("CycleB"), TEXT("ExecOut"), TEXT("CycleC"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("CycleC-A"), TEXT("CycleC"), TEXT("ExecOut"), TEXT("CycleA"), TEXT("ExecIn"))
	);

	const FLayoutPlan Plan = BuildLayout(Snapshot);
	TestFalse(TEXT("a valid cycle is not an error"), Plan.HasErrors());
	TestEqual(TEXT("all cycle nodes were returned"), Plan.Nodes.Num(), 3);
	TestEqual(TEXT("one execution SCC was condensed"), Plan.Statistics.CondensedExecutionCycleCount, 1);
	TestTrue(
		TEXT("cycle condensation is diagnosed"),
		Plan.Diagnostics.ContainsByPredicate([](const FLayoutDiagnostic& Diagnostic)
											 { return Diagnostic.Code == EDiagnosticCode::ExecutionCycleCondensed; })
	);
	for (const FPlannedNodePosition& Node : Plan.Nodes)
	{
		TestTrue(*FString::Printf(TEXT("cycle node '%s' is finite"), *Node.Node.Value), IsFinite(Node.Position));
		TestEqual(*FString::Printf(TEXT("cycle node '%s' shares SCC rank"), *Node.Node.Value), Node.ExecutionRank, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPureProviderGroupingTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Data.PureProviderGrouping",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPureProviderGroupingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot Consumer = MakeExecutionNode(TEXT("Consumer"), 24.0, 24.0, FVector2D{ 160.0, 112.0 });
	Consumer.Ports.Add(MakePort(TEXT("Value0"), EPortDirection::Input, EPortKind::Data, 24.0, 0));
	Consumer.Ports.Add(MakePort(TEXT("Value1"), EPortDirection::Input, EPortKind::Data, 72.0, 1));
	Snapshot.Nodes.Add(MoveTemp(Consumer));
	Snapshot.Nodes.Add(MakePureProvider(TEXT("Provider0"), 24.0));
	Snapshot.Nodes.Add(MakePureProvider(TEXT("Provider1"), 24.0));
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Provider0-Value0"), TEXT("Provider0"), TEXT("ValueOut"), TEXT("Consumer"), TEXT("Value0"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Provider1-Value1"), TEXT("Provider1"), TEXT("ValueOut"), TEXT("Consumer"), TEXT("Value1"))
	);

	FLayoutSettings Settings;
	Settings.PureNodeHorizontalSpacing = 96.0;
	Settings.PureNodeVerticalSpacing = 48.0;
	Settings.CollisionClearance = 32.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	TestFalse(TEXT("pure-provider graph is valid"), Plan.HasErrors());
	const FPlannedNodePosition* Provider0 = FindPlannedNode(Plan, TEXT("Provider0"));
	const FPlannedNodePosition* Provider1 = FindPlannedNode(Plan, TEXT("Provider1"));
	const FPlannedNodePosition* ConsumerPlan = FindPlannedNode(Plan, TEXT("Consumer"));
	const FNodeSnapshot* Provider0Snapshot = FindSnapshotNode(Snapshot, TEXT("Provider0"));
	const FNodeSnapshot* Provider1Snapshot = FindSnapshotNode(Snapshot, TEXT("Provider1"));
	if (Provider0 == nullptr || Provider1 == nullptr || ConsumerPlan == nullptr || Provider0Snapshot == nullptr
		|| Provider1Snapshot == nullptr)
	{
		AddError(TEXT("pure-provider result omitted a required node"));
		return false;
	}

	TestTrue(TEXT("first provider is left of its consumer"), Provider0->Position.X < ConsumerPlan->Position.X);
	TestTrue(TEXT("second provider is left of its consumer"), Provider1->Position.X < ConsumerPlan->Position.X);
	TestTrue(
		TEXT("providers form one readable input column"),
		FMath::IsNearlyEqual(Provider0->Position.X, Provider1->Position.X)
	);
	TestTrue(TEXT("provider order follows consumer input order"), Provider0->Position.Y < Provider1->Position.Y);
	TestFalse(
		TEXT("provider nodes do not overlap"),
		Overlaps(MakeRect(*Provider0, *Provider0Snapshot), MakeRect(*Provider1, *Provider1Snapshot))
	);
	TestTrue(
		TEXT("providers retain the configured pure-node vertical spacing"),
		Provider0->Position.Y + Provider0Snapshot->Size.Y + Settings.PureNodeVerticalSpacing
			<= Provider1->Position.Y + PositionTolerance
	);
	TestEqual(TEXT("providers share the consumer component"), Provider0->ComponentIndex, ConsumerPlan->ComponentIndex);
	TestEqual(TEXT("both providers share the consumer component"), Provider1->ComponentIndex, ConsumerPlan->ComponentIndex);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPureFallbackCollisionTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Data.PureFallbackAvoidsPlacedNode",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPureFallbackCollisionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot Impure = MakeExecutionNode(TEXT("Impure"), 24.0, 48.0, FVector2D{ 176.0, 112.0 });
	Impure.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 80.0));
	Snapshot.Nodes.Add(MoveTemp(Impure));

	FNodeSnapshot CycleA = MakeNode(TEXT("CycleA"), ENodePurity::Pure, FVector2D{ 144.0, 96.0 });
	CycleA.Ports.Add(MakePort(TEXT("ExternalIn"), EPortDirection::Input, EPortKind::Data, 28.0));
	CycleA.Ports.Add(MakePort(TEXT("CycleIn"), EPortDirection::Input, EPortKind::Data, 58.0));
	CycleA.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 72.0));
	Snapshot.Nodes.Add(MoveTemp(CycleA));

	FNodeSnapshot CycleB = MakeNode(TEXT("CycleB"), ENodePurity::Pure, FVector2D{ 128.0, 88.0 });
	CycleB.Ports.Add(MakePort(TEXT("CycleIn"), EPortDirection::Input, EPortKind::Data, 32.0));
	CycleB.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 64.0));
	Snapshot.Nodes.Add(MoveTemp(CycleB));

	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Impure-CycleA"), TEXT("Impure"), TEXT("ValueOut"), TEXT("CycleA"), TEXT("ExternalIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("CycleA-CycleB"), TEXT("CycleA"), TEXT("ValueOut"), TEXT("CycleB"), TEXT("CycleIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("CycleB-CycleA"), TEXT("CycleB"), TEXT("ValueOut"), TEXT("CycleA"), TEXT("CycleIn"))
	);

	FLayoutSettings Settings;
	Settings.CollisionClearance = 32.0;
	Settings.PureNodeVerticalSpacing = 64.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	TestFalse(TEXT("fallback graph is valid"), Plan.HasErrors());
	TestEqual(TEXT("fallback graph retains every node"), Plan.Nodes.Num(), Snapshot.Nodes.Num());
	TestTrue(
		TEXT("cycle fallback is diagnosed"),
		Plan.Diagnostics.ContainsByPredicate([](const FLayoutDiagnostic& Diagnostic)
											 { return Diagnostic.Code == EDiagnosticCode::PureDataCycleFallback; })
	);
	TestAllNodePairsDoNotOverlap(*this, TEXT("pure-cycle fallback"), Snapshot, Plan);

	FGraphSnapshot ReversedSnapshot = Snapshot;
	ReverseSnapshotInsertion(ReversedSnapshot);
	const FLayoutPlan ReversedPlan = BuildLayout(ReversedSnapshot, Settings);
	PlansMatch(*this, TEXT("pure-cycle fallback reversed insertion"), Plan, ReversedPlan);
	return true;
}

FGraphSnapshot MakeNoOverlapStressGraph()
{
	FGraphSnapshot Snapshot;
	FNodeSnapshot Entry = MakeNode(TEXT("Entry"), ENodePurity::Impure, FVector2D{ 176.0, 128.0 });
	Entry.Ports.Add(MakePort(TEXT("ExecIn"), EPortDirection::Input, EPortKind::Execution, 30.0));
	Entry.Ports.Add(
		MakePort(TEXT("Then0"), EPortDirection::Output, EPortKind::Execution, 36.0, 0, EPortPreference::Preferred)
	);
	Entry.Ports.Add(MakePort(TEXT("Then1"), EPortDirection::Output, EPortKind::Execution, 72.0, 1));
	Entry.Ports.Add(MakePort(TEXT("CycleSeed"), EPortDirection::Output, EPortKind::Data, 104.0));
	Snapshot.Nodes.Add(MoveTemp(Entry));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("BranchA"), 28.0, 48.0, FVector2D{ 152.0, 88.0 }));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("BranchB"), 28.0, 48.0, FVector2D{ 136.0, 104.0 }));

	FNodeSnapshot Merge = MakeExecutionNode(TEXT("Merge"), 34.0, 42.0, FVector2D{ 184.0, 128.0 });
	Merge.Ports.Add(MakePort(TEXT("Value0"), EPortDirection::Input, EPortKind::Data, 70.0, 0));
	Merge.Ports.Add(MakePort(TEXT("Value1"), EPortDirection::Input, EPortKind::Data, 102.0, 1));
	Snapshot.Nodes.Add(MoveTemp(Merge));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("Exit"), 30.0, 44.0, FVector2D{ 144.0, 80.0 }));

	FNodeSnapshot Provider0 = MakePureProvider(TEXT("Provider0"), 24.0, FVector2D{ 112.0, 72.0 });
	Provider0.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 48.0));
	Snapshot.Nodes.Add(MoveTemp(Provider0));
	Snapshot.Nodes.Add(MakePureProvider(TEXT("Provider1"), 32.0, FVector2D{ 104.0, 80.0 }));
	Snapshot.Nodes.Add(MakePureProvider(TEXT("NestedProvider"), 24.0, FVector2D{ 96.0, 64.0 }));

	FNodeSnapshot CycleA = MakeNode(TEXT("CycleA"), ENodePurity::Pure, FVector2D{ 144.0, 96.0 });
	CycleA.Ports.Add(MakePort(TEXT("SeedIn"), EPortDirection::Input, EPortKind::Data, 28.0));
	CycleA.Ports.Add(MakePort(TEXT("CycleIn"), EPortDirection::Input, EPortKind::Data, 58.0));
	CycleA.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 72.0));
	Snapshot.Nodes.Add(MoveTemp(CycleA));
	FNodeSnapshot CycleB = MakeNode(TEXT("CycleB"), ENodePurity::Pure, FVector2D{ 128.0, 88.0 });
	CycleB.Ports.Add(MakePort(TEXT("CycleIn"), EPortDirection::Input, EPortKind::Data, 32.0));
	CycleB.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 64.0));
	Snapshot.Nodes.Add(MoveTemp(CycleB));

	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Entry-BranchA"), TEXT("Entry"), TEXT("Then0"), TEXT("BranchA"), TEXT("ExecIn"), 0)
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Entry-BranchB"), TEXT("Entry"), TEXT("Then1"), TEXT("BranchB"), TEXT("ExecIn"), 1)
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("BranchA-Merge"), TEXT("BranchA"), TEXT("ExecOut"), TEXT("Merge"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("BranchB-Merge"), TEXT("BranchB"), TEXT("ExecOut"), TEXT("Merge"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Merge-Exit"), TEXT("Merge"), TEXT("ExecOut"), TEXT("Exit"), TEXT("ExecIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Provider0-Merge"), TEXT("Provider0"), TEXT("ValueOut"), TEXT("Merge"), TEXT("Value0"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Provider1-Merge"), TEXT("Provider1"), TEXT("ValueOut"), TEXT("Merge"), TEXT("Value1"))
	);
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("Nested-Provider0"), TEXT("NestedProvider"), TEXT("ValueOut"), TEXT("Provider0"), TEXT("ValueIn")
	));
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Entry-CycleA"), TEXT("Entry"), TEXT("CycleSeed"), TEXT("CycleA"), TEXT("SeedIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("CycleA-CycleB"), TEXT("CycleA"), TEXT("ValueOut"), TEXT("CycleB"), TEXT("CycleIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("CycleB-CycleA"), TEXT("CycleB"), TEXT("ValueOut"), TEXT("CycleA"), TEXT("CycleIn"))
	);

	FNodeSnapshot Detached1 = MakeExecutionNode(TEXT("Detached1"), 24.0, 48.0, FVector2D{ 152.0, 96.0 });
	Detached1.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 72.0));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("Detached0"), 24.0, 48.0, FVector2D{ 136.0, 80.0 }));
	Snapshot.Nodes.Add(MoveTemp(Detached1));
	Snapshot.Nodes.Add(MakePureProvider(TEXT("DetachedProvider"), 24.0, FVector2D{ 104.0, 72.0 }));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Detached0-Detached1"), TEXT("Detached0"), TEXT("ExecOut"), TEXT("Detached1"), TEXT("ExecIn")
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("DetachedProvider-Detached1"), TEXT("DetachedProvider"), TEXT("ValueOut"), TEXT("Detached1"), TEXT("ValueIn")
	));

	FNodeSnapshot PureSink = MakeNode(TEXT("PureSink"), ENodePurity::Pure, FVector2D{ 136.0, 88.0 });
	PureSink.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 44.0));
	Snapshot.Nodes.Add(MoveTemp(PureSink));
	Snapshot.Nodes.Add(MakePureProvider(TEXT("PureSource"), 24.0, FVector2D{ 112.0, 72.0 }));
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("PureSource-PureSink"), TEXT("PureSource"), TEXT("ValueOut"), TEXT("PureSink"), TEXT("ValueIn"))
	);
	return Snapshot;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutAllPairsNoOverlapTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Invariants.AllPairsNoOverlap",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutAllPairsNoOverlapTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot Snapshot = MakeNoOverlapStressGraph();
	FLayoutSettings Settings;
	Settings.VerticalSpacing = 112.0;
	Settings.PureNodeHorizontalSpacing = 96.0;
	Settings.PureNodeVerticalSpacing = 64.0;
	Settings.CollisionClearance = 40.0;
	Settings.ComponentSpacing = FVector2D{ 384.0, 256.0 };
	Settings.ComponentRowWidth = 1536.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	TestFalse(TEXT("stress graph is valid"), Plan.HasErrors());
	TestEqual(TEXT("stress graph retains every node"), Plan.Nodes.Num(), Snapshot.Nodes.Num());
	TestAllNodePairsDoNotOverlap(*this, TEXT("canonical stress graph"), Snapshot, Plan);

	for (uint32 Seed = 1; Seed <= 4; ++Seed)
	{
		FGraphSnapshot ShuffledSnapshot = Snapshot;
		ShuffleSnapshotInsertion(ShuffledSnapshot, Seed * 0x85ebca6bU);
		const FLayoutPlan ShuffledPlan = BuildLayout(ShuffledSnapshot, Settings);
		const FString Context = FString::Printf(TEXT("stress shuffle seed %u"), Seed);
		PlansMatch(*this, Context, Plan, ShuffledPlan);
		TestAllNodePairsDoNotOverlap(*this, Context, ShuffledSnapshot, ShuffledPlan);
	}
	return true;
}

enum class EComponentPacker : uint8
{
	Anchored,
	CellAligned,
	Authored,
};

[[nodiscard]]
const TCHAR* ComponentPackerName(const EComponentPacker Packer)
{
	switch (Packer)
	{
		case EComponentPacker::Anchored:
			return TEXT("anchored packer");
		case EComponentPacker::CellAligned:
			return TEXT("cell-aligned packer");
		case EComponentPacker::Authored:
			return TEXT("authored packer");
	}
	return TEXT("unknown packer");
}

[[nodiscard]]
FLayoutSettings MakeComponentPackerSettings(const EComponentPacker Packer)
{
	FLayoutSettings Settings;
	Settings.ComponentSpacing = FVector2D{ 320.0, 224.0 };
	Settings.LayoutMode = Packer == EComponentPacker::Authored ? ELayoutMode::PreserveAuthored : ELayoutMode::Reflow;
	Settings.bAlignSubsectionBoundsToCell = Packer == EComponentPacker::CellAligned;
	return Settings;
}

[[nodiscard]]
double ExpectedComponentBandGap(const FLayoutSettings& Settings)
{
	const double Cell = Settings.LayoutCellSize;
	return FMath::CeilToDouble(FMath::Max(Settings.ComponentSpacing.Y, Cell) / Cell) * Cell;
}

[[nodiscard]]
FGraphSnapshot MakeDisconnectedChains(const EComponentPacker Packer)
{
	constexpr double ChainNodeGap = 300.0;
	constexpr double AuthoredChainRowGap = 100.0;
	constexpr int32 NodesPerChain = 2;
	FGraphSnapshot Snapshot;
	const TArray<const TCHAR*> Keys = { TEXT("A0"), TEXT("A1"), TEXT("B0"), TEXT("B1") };
	for (int32 Index = 0; Index < Keys.Num(); ++Index)
	{
		FNodeSnapshot Node = MakeExecutionNode(Keys[Index]);
		if (Packer == EComponentPacker::Authored)
		{
			const int32 Chain = Index / NodesPerChain;
			const int32 Step = Index % NodesPerChain;
			Node = WithOriginalPosition(MoveTemp(Node), FVector2D{ ChainNodeGap * Step, AuthoredChainRowGap * Chain });
		}
		Snapshot.Nodes.Add(MoveTemp(Node));
	}
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(TEXT("A0-A1"), TEXT("A0"), TEXT("ExecOut"), TEXT("A1"), TEXT("ExecIn")));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(TEXT("B0-B1"), TEXT("B0"), TEXT("ExecOut"), TEXT("B1"), TEXT("ExecIn")));
	return Snapshot;
}

void TestDisconnectedChainsPacking(FAutomationTestBase& Test, const EComponentPacker Packer)
{
	const FString Context = ComponentPackerName(Packer);
	const FGraphSnapshot Snapshot = MakeDisconnectedChains(Packer);
	const FLayoutSettings Settings = MakeComponentPackerSettings(Packer);
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	Test.TestFalse(*(Context + TEXT(": the plan is valid")), Plan.HasErrors());
	Test.TestEqual(*(Context + TEXT(": two components were found")), Plan.Statistics.ComponentCount, 2);
	const FPlannedNodePosition* A0 = FindPlannedNode(Plan, TEXT("A0"));
	const FPlannedNodePosition* A1 = FindPlannedNode(Plan, TEXT("A1"));
	const FPlannedNodePosition* B0 = FindPlannedNode(Plan, TEXT("B0"));
	const FPlannedNodePosition* B1 = FindPlannedNode(Plan, TEXT("B1"));
	if (A0 == nullptr || A1 == nullptr || B0 == nullptr || B1 == nullptr)
	{
		Test.AddError(Context + TEXT(": component packing result omitted a required node"));
		return;
	}

	Test.TestEqual(*(Context + TEXT(": A nodes share a component")), A0->ComponentIndex, A1->ComponentIndex);
	Test.TestEqual(*(Context + TEXT(": B nodes share a component")), B0->ComponentIndex, B1->ComponentIndex);
	Test.TestNotEqual(
		*(Context + TEXT(": disconnected chains have distinct components")), A0->ComponentIndex, B0->ComponentIndex
	);
	const auto Bottom = [&Snapshot](const FPlannedNodePosition& Node)
	{ return Node.Position.Y + FindSnapshotNode(Snapshot, *Node.Node.Value)->Size.Y; };
	const double ABottom = FMath::Max(Bottom(*A0), Bottom(*A1));
	const double BTop = FMath::Min(B0->Position.Y, B1->Position.Y);
	const double BandGap = ExpectedComponentBandGap(Settings);
	Test.TestTrue(
		*(Context + TEXT(": components share one root column")),
		FMath::IsNearlyEqual(A0->Position.X, B0->Position.X, PositionTolerance)
	);
	Test.TestTrue(
		*FString::Printf(
			TEXT("%s: components stack without overlap and with the cell-snapped component gap %.0f (A bottom %.0f, B top %.0f)"),
			*Context,
			BandGap,
			ABottom,
			BTop
		),
		ABottom + BandGap <= BTop + PositionTolerance
	);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutDisconnectedComponentPackingTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Components.DisconnectedPacking",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutDisconnectedComponentPackingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	for (const EComponentPacker Packer :
		 { EComponentPacker::Anchored, EComponentPacker::CellAligned, EComponentPacker::Authored })
	{
		TestDisconnectedChainsPacking(*this, Packer);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutNonPositiveCellTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Settings.NonPositiveCellIsRejected",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutNonPositiveCellTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	constexpr int32 BranchFitGapCells = 4;
	const FGraphSnapshot Snapshot = MakeDeterminismGraph();
	for (const double CellSize : { 0.0, -128.0 })
	{
		FLayoutSettings Settings;
		Settings.LayoutMode = ELayoutMode::Reflow;
		Settings.BranchPathGapCells = BranchFitGapCells;
		Settings.LayoutCellSize = CellSize;
		const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
		TestTrue(*FString::Printf(TEXT("cell %.0f: the plan reports an error"), CellSize), Plan.HasErrors());
		TestTrue(
			*FString::Printf(TEXT("cell %.0f: the error names the invalid layout cell"), CellSize),
			Plan.Diagnostics.ContainsByPredicate(
				[](const FLayoutDiagnostic& Diagnostic)
				{
					return Diagnostic.Code == EDiagnosticCode::InvalidLayoutCell
						&& Diagnostic.Severity == EDiagnosticSeverity::Error;
				}
			)
		);
		for (const FPlannedNodePosition& Node : Plan.Nodes)
		{
			TestTrue(
				*FString::Printf(TEXT("cell %.0f: node '%s' is finite"), CellSize, *Node.Node.Value), IsFinite(Node.Position)
			);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutNoGridColumnsTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Grid.NonePolicyLeavesColumnsUnrounded",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutNoGridColumnsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	constexpr double NodeWidth = 100.0;
	constexpr double ColumnGap = 70.0;
	constexpr double CellSize = 50.0;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("FreeA"), 32.0, 32.0, FVector2D{ NodeWidth, 80.0 }));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("FreeB"), 32.0, 32.0, FVector2D{ NodeWidth, 80.0 }));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("FreeA-B"), TEXT("FreeA"), TEXT("ExecOut"), TEXT("FreeB"), TEXT("ExecIn"))
	);

	FLayoutSettings Settings;
	Settings.LayoutMode = ELayoutMode::Reflow;
	Settings.GridPolicy = EGridPolicy::None;
	Settings.LayoutCellSize = CellSize;
	Settings.HorizontalSpacing = ColumnGap;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* A = FindPlannedNode(Plan, TEXT("FreeA"));
	const FPlannedNodePosition* B = FindPlannedNode(Plan, TEXT("FreeB"));
	if (A == nullptr || B == nullptr)
	{
		AddError(TEXT("no-grid plan omitted a required node"));
		return false;
	}

	TestFalse(TEXT("the no-grid graph is valid"), Plan.HasErrors());
	TestEqual(
		TEXT("without a grid the next column starts exactly one column gap after the widest node"),
		B->Position.X - A->Position.X,
		NodeWidth + ColumnGap
	);
	return true;
}

[[nodiscard]]
FGraphSnapshot MakeReaderFollowsProviderGraph()
{
	FGraphSnapshot Snapshot;
	FNodeSnapshot Reader = MakeExecutionNode(TEXT("AReader"));
	Reader.Ports.Add(MakePort(TEXT("FromProvider"), EPortDirection::Input, EPortKind::Data, 56.0));
	Reader.Ports.Add(MakePort(TEXT("ToLast"), EPortDirection::Output, EPortKind::Data, 56.0));
	Snapshot.Nodes.Add(MoveTemp(Reader));
	FNodeSnapshot Provider = MakeExecutionNode(TEXT("BProvider"));
	Provider.Ports.Add(MakePort(TEXT("Value"), EPortDirection::Output, EPortKind::Data, 56.0));
	Snapshot.Nodes.Add(MoveTemp(Provider));
	FNodeSnapshot Last = MakeExecutionNode(TEXT("CLast"));
	Last.Ports.Add(MakePort(TEXT("FromProvider"), EPortDirection::Input, EPortKind::Data, 56.0, 0));
	Last.Ports.Add(MakePort(TEXT("FromReader"), EPortDirection::Input, EPortKind::Data, 72.0, 1));
	Snapshot.Nodes.Add(MoveTemp(Last));
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Provider-Reader"), TEXT("BProvider"), TEXT("Value"), TEXT("AReader"), TEXT("FromProvider"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Provider-Last"), TEXT("BProvider"), TEXT("Value"), TEXT("CLast"), TEXT("FromProvider"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Reader-Last"), TEXT("AReader"), TEXT("ToLast"), TEXT("CLast"), TEXT("FromReader"))
	);
	return Snapshot;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutReaderOrderTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.DataFlowOrder.ReaderNeverPrecedesItsProvider",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutReaderOrderTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot Snapshot = MakeReaderFollowsProviderGraph();
	struct FMode
	{
		EOrderGroupsByDataFlow Order;
		const TCHAR* Name;
	};
	const FMode Modes[] = {
		{ EOrderGroupsByDataFlow::ProviderAboveReader,   TEXT("ProviderAboveReader")   },
		{ EOrderGroupsByDataFlow::ReadersFollowProvider, TEXT("ReadersFollowProvider") },
	};
	for (const FMode& Mode : Modes)
	{
		FLayoutSettings Settings;
		Settings.LayoutMode = ELayoutMode::Reflow;
		Settings.OrderGroupsByDataFlow = Mode.Order;
		const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
		TestFalse(*FString::Printf(TEXT("%s: the plan is valid"), Mode.Name), Plan.HasErrors());
		TestEqual(*FString::Printf(TEXT("%s: each node is its own group"), Mode.Name), Plan.Statistics.ComponentCount, 3);
		for (const FDataEdgeSnapshot& Edge : Snapshot.DataEdges)
		{
			const FPlannedNodePosition* Source = FindPlannedNode(Plan, *Edge.Source.Node.Value);
			const FPlannedNodePosition* Target = FindPlannedNode(Plan, *Edge.Target.Node.Value);
			if (Source == nullptr || Target == nullptr)
			{
				AddError(FString::Printf(TEXT("%s: edge '%s' lost an endpoint"), Mode.Name, *Edge.Key.Value));
				continue;
			}
			TestTrue(
				*FString::Printf(
					TEXT("%s: provider '%s' (Y %.0f) is above its reader '%s' (Y %.0f)"),
					Mode.Name,
					*Edge.Source.Node.Value,
					Source->Position.Y,
					*Edge.Target.Node.Value,
					Target->Position.Y
				),
				Source->Position.Y < Target->Position.Y
			);
		}
	}
	return true;
}

[[nodiscard]]
FGraphSnapshot MakeBoundEventOrderGraph()
{
	FGraphSnapshot Snapshot;
	FNodeSnapshot Bound = MakeExecutionNode(TEXT("Alpha"));
	FPortSnapshot Delegate = MakePort(TEXT("OnDone"), EPortDirection::Output, EPortKind::Data, 56.0);
	Delegate.bDelegate = true;
	Bound.Ports.Add(Delegate);
	Snapshot.Nodes.Add(MoveTemp(Bound));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("AlphaBody")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("Bravo")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("BravoBody")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("Charlie")));
	FNodeSnapshot Bind = MakeExecutionNode(TEXT("CharlieBind"));
	Bind.Ports.Add(MakePort(TEXT("Event"), EPortDirection::Input, EPortKind::Data, 56.0));
	Snapshot.Nodes.Add(MoveTemp(Bind));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Alpha.Exec"), TEXT("Alpha"), TEXT("ExecOut"), TEXT("AlphaBody"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Bravo.Exec"), TEXT("Bravo"), TEXT("ExecOut"), TEXT("BravoBody"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Charlie.Exec"), TEXT("Charlie"), TEXT("ExecOut"), TEXT("CharlieBind"), TEXT("ExecIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Alpha.Bind"), TEXT("Alpha"), TEXT("OnDone"), TEXT("CharlieBind"), TEXT("Event"))
	);
	return Snapshot;
}

[[nodiscard]]
FString RootsTopToBottom(const FLayoutPlan& Plan, const TArray<const TCHAR*>& Roots)
{
	TArray<const FPlannedNodePosition*> Planned;
	for (const TCHAR* Root : Roots)
	{
		if (const FPlannedNodePosition* Node = FindPlannedNode(Plan, Root)) { Planned.Add(Node); }
	}
	Planned.Sort([](const FPlannedNodePosition& A, const FPlannedNodePosition& B) { return A.Position.Y < B.Position.Y; });
	FString Order;
	for (const FPlannedNodePosition* Node : Planned)
	{
		Order += Node->Node.Value + TEXT(" ");
	}
	return Order.TrimEnd();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutBoundEventOrderTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.BoundEvents.AfterBinderOrEntryOrder",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutBoundEventOrderTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot Snapshot = MakeBoundEventOrderGraph();
	const TArray<const TCHAR*> Roots = { TEXT("Alpha"), TEXT("Bravo"), TEXT("Charlie") };
	FLayoutSettings Settings;
	Settings.LayoutMode = ELayoutMode::Reflow;

	Settings.bBoundEventsFollowBinder = false;
	const FLayoutPlan EntryOrder = BuildLayout(Snapshot, Settings);
	TestFalse(TEXT("EntryOrder: the plan is valid"), EntryOrder.HasErrors());
	TestEqual(
		TEXT("EntryOrder: event groups follow entry order"),
		RootsTopToBottom(EntryOrder, Roots),
		FString(TEXT("Alpha Bravo Charlie"))
	);

	Settings.bBoundEventsFollowBinder = true;
	const FLayoutPlan AfterBinder = BuildLayout(Snapshot, Settings);
	TestFalse(TEXT("AfterBinder: the plan is valid"), AfterBinder.HasErrors());
	TestEqual(
		TEXT("AfterBinder: the bound event comes right after its binder's group"),
		RootsTopToBottom(AfterBinder, Roots),
		FString(TEXT("Bravo Charlie Alpha"))
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutHybridGridTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Grid.HybridExecution",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutHybridGridTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("GridA"), 13.0, 37.0, FVector2D{ 123.0, 80.0 }));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("GridB"), 13.0, 37.0, FVector2D{ 123.0, 80.0 }));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("GridA-B"), TEXT("GridA"), TEXT("ExecOut"), TEXT("GridB"), TEXT("ExecIn"), INDEX_NONE, EAlignmentPreference::Preferred
	));

	FLayoutSettings Settings;
	Settings.HorizontalSpacing = 150.0;
	Settings.GridPolicy = EGridPolicy::HybridExecution;
	Settings.GridSize = FVector2D{ 16.0, 16.0 };
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* A = FindPlannedNode(Plan, TEXT("GridA"));
	const FPlannedNodePosition* B = FindPlannedNode(Plan, TEXT("GridB"));
	if (A == nullptr || B == nullptr)
	{
		AddError(TEXT("hybrid-grid result omitted a required node"));
		return false;
	}

	TestTrue(TEXT("first rank column is grid snapped"), IsOnGrid(A->Position.X, Settings.GridSize.X));
	TestTrue(TEXT("second rank column is grid snapped"), IsOnGrid(B->Position.X, Settings.GridSize.X));
	TestTrue(TEXT("alignment block anchor is grid snapped"), IsOnGrid(A->Position.Y, Settings.GridSize.Y));
	TestTrue(
		TEXT("horizontal clearance is respected before snapping"),
		B->Position.X + PositionTolerance >= A->Position.X + 123.0 + Settings.HorizontalSpacing
	);
	TestTrue(
		TEXT("hybrid mode preserves exact execution-pin alignment"),
		FMath::IsNearlyEqual(A->Position.Y + 37.0, B->Position.Y + 13.0, PositionTolerance)
	);
	TestFalse(
		TEXT("hybrid mode may keep a node off-grid to preserve its pin offset"),
		IsOnGrid(B->Position.Y, Settings.GridSize.Y)
	);
	return true;
}

FLayoutSettings MakePreserveAuthoredSettings()
{
	FLayoutSettings Settings;
	Settings.LayoutMode = ELayoutMode::PreserveAuthored;
	Settings.LayoutCellSize = 50.0;
	Settings.GridPolicy = EGridPolicy::HybridExecution;
	Settings.GridSize = FVector2D{ 16.0, 16.0 };
	return Settings;
}

FLayoutSettings MakeCanonicalReflowSettings()
{
	FLayoutSettings Settings;
	Settings.LayoutMode = ELayoutMode::Reflow;
	Settings.LayoutCellSize = 50.0;
	Settings.HorizontalSpacing = 50.0;
	Settings.VerticalSpacing = 50.0;
	Settings.BranchSpacing = 50.0;
	Settings.PureNodeHorizontalSpacing = 50.0;
	Settings.PureNodeVerticalSpacing = 50.0;
	Settings.CollisionClearance = 0.0;
	Settings.ComponentSpacing = FVector2D{ 50.0, 200.0 };
	Settings.GridPolicy = EGridPolicy::HybridExecution;
	Settings.GridSize = FVector2D{ 16.0, 16.0 };
	return Settings;
}

FGraphSnapshot MakePreservedEventIslandsGraph(const ECrossIslandDataEdge CrossIslandDataEdge)
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("ZUpperRoot")), FVector2D{ 124.0, 113.0 }));
	FNodeSnapshot UpperTail = WithOriginalPosition(MakeExecutionNode(TEXT("ZUpperTail")), FVector2D{ 405.0, 117.0 });
	UpperTail.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 60.0));
	Snapshot.Nodes.Add(MoveTemp(UpperTail));

	FNodeSnapshot LowerRoot = WithOriginalPosition(MakeExecutionNode(TEXT("ALowerRoot")), FVector2D{ 126.0, 691.0 });
	LowerRoot.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 60.0));
	Snapshot.Nodes.Add(MoveTemp(LowerRoot));
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("ALowerTail")), FVector2D{ 410.0, 695.0 }));

	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Upper.Execution"), TEXT("ZUpperRoot"), TEXT("ExecOut"), TEXT("ZUpperTail"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Lower.Execution"), TEXT("ALowerRoot"), TEXT("ExecOut"), TEXT("ALowerTail"), TEXT("ExecIn"))
	);
	if (CrossIslandDataEdge == ECrossIslandDataEdge::Add)
	{
		Snapshot.DataEdges.Add(MakeDataEdge(
			TEXT("CrossIsland.Data"), TEXT("ZUpperTail"), TEXT("ValueOut"), TEXT("ALowerRoot"), TEXT("ValueIn")
		));
	}
	return Snapshot;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutCanonicalReflowSubsectionsTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.CanonicalReflow.VerticalSubsectionsAndMajorGrid",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutCanonicalReflowSubsectionsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot UpperRoot = MakeExecutionNode(TEXT("UpperRoot"), 24.0, 36.0, FVector2D{ 130.0, 80.0 });
	UpperRoot.Ports.Add(MakePort(TEXT("SharedOut"), EPortDirection::Output, EPortKind::Data, 60.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(UpperRoot), FVector2D{ 700.0, 300.0 }));
	FNodeSnapshot UpperTail = MakeExecutionNode(TEXT("UpperTail"), 20.0, 28.0, FVector2D{ 220.0, 120.0 });
	UpperTail.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 72.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(UpperTail), FVector2D{ 1100.0, 300.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("UpperProvider"), 20.0, FVector2D{ 170.0, 70.0 }), FVector2D{ 850.0, 100.0 }
	));

	FNodeSnapshot LowerRoot = MakeExecutionNode(TEXT("LowerRoot"), 24.0, 36.0, FVector2D{ 150.0, 90.0 });
	LowerRoot.Ports.Add(MakePort(TEXT("SharedIn"), EPortDirection::Input, EPortKind::Data, 64.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(LowerRoot), FVector2D{ 720.0, 900.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("LowerTail"), 20.0, 28.0, FVector2D{ 140.0, 100.0 }), FVector2D{ 1100.0, 900.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("LoosePure"), 20.0, FVector2D{ 120.0, 60.0 }), FVector2D{ 100.0, -400.0 }
	));

	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Upper.Execution"), TEXT("UpperRoot"), TEXT("ExecOut"), TEXT("UpperTail"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Lower.Execution"), TEXT("LowerRoot"), TEXT("ExecOut"), TEXT("LowerTail"), TEXT("ExecIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Upper.Provider"), TEXT("UpperProvider"), TEXT("ValueOut"), TEXT("UpperTail"), TEXT("ValueIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Cross.Subsection"), TEXT("UpperRoot"), TEXT("SharedOut"), TEXT("LowerRoot"), TEXT("SharedIn"))
	);

	const FLayoutSettings Settings = MakeCanonicalReflowSettings();
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* UpperRootPlan = FindPlannedNode(Plan, TEXT("UpperRoot"));
	const FPlannedNodePosition* UpperTailPlan = FindPlannedNode(Plan, TEXT("UpperTail"));
	const FPlannedNodePosition* UpperProviderPlan = FindPlannedNode(Plan, TEXT("UpperProvider"));
	const FPlannedNodePosition* LowerRootPlan = FindPlannedNode(Plan, TEXT("LowerRoot"));
	const FPlannedNodePosition* LowerTailPlan = FindPlannedNode(Plan, TEXT("LowerTail"));
	const FPlannedNodePosition* LoosePurePlan = FindPlannedNode(Plan, TEXT("LoosePure"));
	if (UpperRootPlan == nullptr || UpperTailPlan == nullptr || UpperProviderPlan == nullptr || LowerRootPlan == nullptr
		|| LowerTailPlan == nullptr || LoosePurePlan == nullptr)
	{
		AddError(TEXT("canonical reflow omitted a required node"));
		return false;
	}

	TestFalse(TEXT("canonical reflow graph is valid"), Plan.HasErrors());
	TestEqual(
		TEXT("cross-subsection data stays separate and a loose pure island remains independent"),
		Plan.Statistics.ComponentCount,
		3
	);
	const bool bUpperFirst = UpperRootPlan->Position.Y < LowerRootPlan->Position.Y;
	const FPlannedNodePosition* FirstRootPlan = bUpperFirst ? UpperRootPlan : LowerRootPlan;
	const FPlannedNodePosition* SecondRootPlan = bUpperFirst ? LowerRootPlan : UpperRootPlan;
	TestTrue(TEXT("first execution root is local origin"), NearlyEqual(FirstRootPlan->Position, FVector2D::ZeroVector));
	TestTrue(
		TEXT("execution roots share one document column"),
		FMath::IsNearlyEqual(UpperRootPlan->Position.X, LowerRootPlan->Position.X, PositionTolerance)
	);
	TestTrue(TEXT("later execution roots use the four-cell cadence"), IsOnGrid(SecondRootPlan->Position.Y, 200.0));
	TestTrue(
		TEXT("a loose data-only island authored above the document is packed after execution subsections"),
		LoosePurePlan->Position.Y > SecondRootPlan->Position.Y
	);

	double FirstBoundsBottom = -DBL_MAX;
	double SecondBoundsTop = DBL_MAX;
	for (const FPlannedNodePosition& Node : Plan.Nodes)
	{
		const FNodeSnapshot* SnapshotNode = FindSnapshotNode(Snapshot, *Node.Node.Value);
		if (SnapshotNode == nullptr) { continue; }
		if (Node.ComponentIndex == FirstRootPlan->ComponentIndex)
		{
			FirstBoundsBottom = FMath::Max(FirstBoundsBottom, Node.Position.Y + SnapshotNode->Size.Y);
		}
		if (Node.ComponentIndex == SecondRootPlan->ComponentIndex)
		{
			SecondBoundsTop = FMath::Min(SecondBoundsTop, Node.Position.Y);
		}
	}
	TestTrue(
		TEXT("complete subsection bounds retain a four-cell vertical gutter"),
		SecondBoundsTop + PositionTolerance >= FirstBoundsBottom + 200.0
	);
	TestTrue(TEXT("execution columns use the major grid"), IsOnGrid(UpperTailPlan->Position.X, 50.0));
	TestTrue(TEXT("provider columns use the major grid"), IsOnGrid(UpperProviderPlan->Position.X, 50.0));
	TestTrue(
		TEXT("widest prior node leaves at least one cell before the next execution column"),
		UpperTailPlan->Position.X + PositionTolerance >= UpperRootPlan->Position.X + 130.0 + 50.0
	);
	TestTrue(
		TEXT("primary upper execution pins are straight"),
		FMath::IsNearlyEqual(UpperRootPlan->Position.Y + 36.0, UpperTailPlan->Position.Y + 20.0, PositionTolerance)
	);
	TestTrue(
		TEXT("primary lower execution pins are straight"),
		FMath::IsNearlyEqual(LowerRootPlan->Position.Y + 36.0, LowerTailPlan->Position.Y + 20.0, PositionTolerance)
	);
	TestAllNodePairsDoNotOverlap(*this, TEXT("canonical reflow"), Snapshot, Plan);

	const FGraphSnapshot FixedPointSnapshot = UsePlanAsAuthoredSnapshot(Snapshot, Plan);
	PlansMatch(
		*this, TEXT("canonical reflow fixed point"), Plan, BuildLayout(FixedPointSnapshot, Settings), EDisplacementCheck::Skip
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutCommentGroupOrderTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.CanonicalReflow.CommentGroupsReadConsecutively",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutCommentGroupOrderTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const auto MakeGraph = [](const int32 CPriority, const TArray<TArray<const TCHAR*>>& Groups)
	{
		FGraphSnapshot Snapshot;
		for (const TCHAR* Name : { TEXT("A"), TEXT("B"), TEXT("C") })
		{
			const FString Root = FString(Name) + TEXT("Root");
			const FString Tail = FString(Name) + TEXT("Tail");
			FNodeSnapshot RootNode = MakeNode(*Root, ENodePurity::Impure, FVector2D{ 128.0, 80.0 });
			RootNode.Ports.Add(MakePort(
				TEXT("ExecOut"), EPortDirection::Output, EPortKind::Execution, 32.0, 0, EPortPreference::Preferred
			));
			if (FCString::Strcmp(Name, TEXT("C")) == 0) { RootNode.SubsectionPriority = CPriority; }
			Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(RootNode), FVector2D{ 0.0, 0.0 }));
			Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(*Tail), FVector2D{ 300.0, 0.0 }));
			Snapshot.ExecutionEdges.Add(
				MakeExecutionEdge(*(FString(Name) + TEXT(".Exec")), *Root, TEXT("ExecOut"), *Tail, TEXT("ExecIn"))
			);
		}
		Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("EDead")), FVector2D{ 0.0, 0.0 }));
		Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("EDeadTail")), FVector2D{ 300.0, 0.0 }));
		Snapshot.ExecutionEdges.Add(
			MakeExecutionEdge(TEXT("E.Exec"), TEXT("EDead"), TEXT("ExecOut"), TEXT("EDeadTail"), TEXT("ExecIn"))
		);
		Snapshot.Nodes.Add(WithOriginalPosition(MakePureProvider(TEXT("DLoose")), FVector2D{ 0.0, 0.0 }));
		for (const TArray<const TCHAR*>& Members : Groups)
		{
			FCommentGroupSnapshot& Group = Snapshot.CommentGroups.AddDefaulted_GetRef();
			for (const TCHAR* Member : Members)
			{
				Group.Members.Add(FNodeKey(Member));
			}
		}
		return Snapshot;
	};
	FLayoutSettings Settings = MakeCanonicalReflowSettings();
	Settings.bOrderSubsectionsByLifecycle = true;
	const auto ReadingOrder = [this, &Settings](const FGraphSnapshot& Snapshot)
	{
		const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
		TestFalse(TEXT("plan is valid"), Plan.HasErrors());
		TArray<TPair<double, FString>> Tops;
		for (const TCHAR* Name : { TEXT("ARoot"), TEXT("BRoot"), TEXT("CRoot"), TEXT("DLoose"), TEXT("EDead") })
		{
			if (const FPlannedNodePosition* Node = FindPlannedNode(Plan, Name))
			{
				Tops.Emplace(Node->Position.Y, FString(Name).Left(1));
			}
		}
		Tops.Sort([](const TPair<double, FString>& L, const TPair<double, FString>& R) { return L.Key < R.Key; });
		FString Order;
		for (const TPair<double, FString>& Top : Tops)
		{
			Order += Top.Value;
		}
		return Order;
	};
	struct FCase
	{
		const TCHAR* Label;
		int32 CPriority;
		TArray<TArray<const TCHAR*>> Groups;
		const TCHAR* Expected;
	};
	const int32 Event = EntryPointPriority::Event;
	const int32 Tick = EntryPointPriority::Tick;
	TArray<FCase> Cases;
	Cases.Add({ TEXT("no comment: name order, unreachable then data-only last"), Event, {}, TEXT("ABCED") });
	Cases.Add(
		{ TEXT("a comment over A and C reads C right after A"), Event, { { TEXT("ATail"), TEXT("CRoot") } }, TEXT("ACBED") }
	);
	Cases.Add(
		{
			TEXT("two comments group independently"),
			Event,
			{ { TEXT("BRoot"), TEXT("DLoose") }, { TEXT("ARoot"), TEXT("CTail") } },
			TEXT("ACBDE")
    }
	);
	Cases.Add(
		{ TEXT("a data-only island follows its comment's subsection"), Event, { { TEXT("ARoot"), TEXT("DLoose") } }, TEXT("ADBCE") }
	);
	Cases.Add(
		{ TEXT("lifecycle bands win: a comment never moves an entry across a band"),
		  Tick,
		  { { TEXT("ARoot"), TEXT("CRoot") } },
		  TEXT("CABED") }
	);
	Cases.Add(
		{ TEXT("an unreachable chain has no band and follows its comment's entry"),
		  Tick,
		  { { TEXT("CTail"), TEXT("EDeadTail") } },
		  TEXT("CEABD") }
	);
	Cases.Add(
		{ TEXT("an unreachable chain follows its comment's entry, ahead of later entries"),
		  Event,
		  { { TEXT("EDead"), TEXT("BRoot") } },
		  TEXT("ABECD") }
	);
	for (const FCase& Case : Cases)
	{
		TestEqual(Case.Label, ReadingOrder(MakeGraph(Case.CPriority, Case.Groups)), FString(Case.Expected));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedEventIslandAnchorsTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.EventIslandAnchorsAndVerticalOrder",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedEventIslandAnchorsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot Snapshot = MakePreservedEventIslandsGraph(ECrossIslandDataEdge::Omit);
	const FLayoutSettings Settings = MakePreserveAuthoredSettings();
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* UpperRoot = FindPlannedNode(Plan, TEXT("ZUpperRoot"));
	const FPlannedNodePosition* UpperTail = FindPlannedNode(Plan, TEXT("ZUpperTail"));
	const FPlannedNodePosition* LowerRoot = FindPlannedNode(Plan, TEXT("ALowerRoot"));
	const FPlannedNodePosition* LowerTail = FindPlannedNode(Plan, TEXT("ALowerTail"));
	if (UpperRoot == nullptr || UpperTail == nullptr || LowerRoot == nullptr || LowerTail == nullptr)
	{
		AddError(TEXT("preserved event-island plan omitted a required node"));
		return false;
	}

	TestFalse(TEXT("the preserved event-island graph is valid"), Plan.HasErrors());
	TestEqual(TEXT("the two event islands remain distinct components"), Plan.Statistics.ComponentCount, 2);
	TestTrue(
		TEXT("the upper event root retains its authored cell anchor"),
		NearlyEqual(UpperRoot->Position, FVector2D{ 150.0, 100.0 })
	);
	TestTrue(
		TEXT("the lower event root retains its authored cell anchor"),
		NearlyEqual(LowerRoot->Position, FVector2D{ 150.0, 700.0 })
	);
	TestTrue(
		TEXT("reverse-lexical keys do not invert authored island order"), UpperRoot->Position.Y < LowerRoot->Position.Y
	);
	TestTrue(
		TEXT("event islands sharing an authored start column are not shelf-packed"),
		FMath::IsNearlyEqual(UpperRoot->Position.X, LowerRoot->Position.X)
	);
	TestEqual(TEXT("upper execution nodes share an island"), UpperRoot->ComponentIndex, UpperTail->ComponentIndex);
	TestEqual(TEXT("lower execution nodes share an island"), LowerRoot->ComponentIndex, LowerTail->ComponentIndex);
	TestNotEqual(TEXT("the authored islands keep distinct identities"), UpperRoot->ComponentIndex, LowerRoot->ComponentIndex);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedStartColumnScopeTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.ExecutionRootsShareScopeWideStartColumn",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedStartColumnScopeTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("FirstEventRoot")), FVector2D{ 100.0, 100.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("SecondEventRoot")), FVector2D{ 150.0, 500.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("FirstDataIsland"), 24.0, FVector2D{ 100.0, 60.0 }), FVector2D{ 124.0, 900.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("SecondDataIsland"), 24.0, FVector2D{ 100.0, 60.0 }), FVector2D{ 126.0, 1300.0 }
	));

	const FLayoutPlan Plan = BuildLayout(Snapshot, MakePreserveAuthoredSettings());
	const FPlannedNodePosition* FirstEventRoot = FindPlannedNode(Plan, TEXT("FirstEventRoot"));
	const FPlannedNodePosition* SecondEventRoot = FindPlannedNode(Plan, TEXT("SecondEventRoot"));
	const FPlannedNodePosition* FirstDataIsland = FindPlannedNode(Plan, TEXT("FirstDataIsland"));
	const FPlannedNodePosition* SecondDataIsland = FindPlannedNode(Plan, TEXT("SecondDataIsland"));
	if (FirstEventRoot == nullptr || SecondEventRoot == nullptr || FirstDataIsland == nullptr || SecondDataIsland == nullptr)
	{
		AddError(TEXT("start-column scope plan omitted a required node"));
		return false;
	}

	TestFalse(TEXT("the start-column scope graph is valid"), Plan.HasErrors());
	TestTrue(
		TEXT("all execution roots share the scope-wide median major-grid column"),
		FMath::IsNearlyEqual(FirstEventRoot->Position.X, 150.0, PositionTolerance)
			&& FMath::IsNearlyEqual(SecondEventRoot->Position.X, 150.0, PositionTolerance)
	);
	TestTrue(
		TEXT("nearby data-only islands are not coerced into an event-start column"),
		FMath::IsNearlyEqual(FirstDataIsland->Position.X, 100.0, PositionTolerance)
			&& FMath::IsNearlyEqual(SecondDataIsland->Position.X, 150.0, PositionTolerance)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedEventIslandGutterTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.EventIslandsHonorConfiguredGutter",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedEventIslandGutterTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("UpperRoot")), FVector2D{ 100.0, 100.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("UpperTail")), FVector2D{ 350.0, 100.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("LowerRoot")), FVector2D{ 100.0, 150.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("LowerTail")), FVector2D{ 350.0, 150.0 }));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Upper.Execution"), TEXT("UpperRoot"), TEXT("ExecOut"), TEXT("UpperTail"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Lower.Execution"), TEXT("LowerRoot"), TEXT("ExecOut"), TEXT("LowerTail"), TEXT("ExecIn"))
	);

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.ComponentSpacing.Y = 275.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* UpperRoot = FindPlannedNode(Plan, TEXT("UpperRoot"));
	const FPlannedNodePosition* LowerRoot = FindPlannedNode(Plan, TEXT("LowerRoot"));
	if (UpperRoot == nullptr || LowerRoot == nullptr)
	{
		AddError(TEXT("event-island gutter plan omitted a root"));
		return false;
	}

	const double SnappedGutter = 300.0;
	TestFalse(TEXT("the event-island gutter graph is valid"), Plan.HasErrors());
	TestTrue(
		TEXT("the later event island clears the earlier island by the configured snapped gutter"),
		LowerRoot->Position.Y >= UpperRoot->Position.Y + 80.0 + SnappedGutter - PositionTolerance
	);
	TestTrue(TEXT("the shifted event root stays on the coarse cell"), IsOnGrid(LowerRoot->Position.Y, 50.0));
	TestTrue(
		TEXT("vertical packing retains the authored start column"),
		FMath::IsNearlyEqual(UpperRoot->Position.X, LowerRoot->Position.X, PositionTolerance)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedAuthoredColumnExpansionTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.AuthoredExecutionColumnsAreExpandOnly",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedAuthoredColumnExpansionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("SpaciousRoot"), 24.0, 24.0, FVector2D{ 100.0, 80.0 }), FVector2D{ 125.0, 125.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("ExpandedMiddle"), 24.0, 24.0, FVector2D{ 100.0, 80.0 }), FVector2D{ 325.0, 125.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("SpaciousTail"), 24.0, 24.0, FVector2D{ 140.0, 80.0 }), FVector2D{ 1125.0, 125.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("ClusterPeer"), 24.0, 24.0, FVector2D{ 100.0, 80.0 }), FVector2D{ 126.0, 825.0 }
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Spacious.First"), TEXT("SpaciousRoot"), TEXT("ExecOut"), TEXT("ExpandedMiddle"), TEXT("ExecIn")
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Spacious.Second"), TEXT("ExpandedMiddle"), TEXT("ExecOut"), TEXT("SpaciousTail"), TEXT("ExecIn")
	));

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.HorizontalSpacing = 160.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* Root = FindPlannedNode(Plan, TEXT("SpaciousRoot"));
	const FPlannedNodePosition* Middle = FindPlannedNode(Plan, TEXT("ExpandedMiddle"));
	const FPlannedNodePosition* Tail = FindPlannedNode(Plan, TEXT("SpaciousTail"));
	const FPlannedNodePosition* ClusterPeer = FindPlannedNode(Plan, TEXT("ClusterPeer"));
	if (Root == nullptr || Middle == nullptr || Tail == nullptr || ClusterPeer == nullptr)
	{
		AddError(TEXT("authored-column expansion plan omitted a required node"));
		return false;
	}

	TestFalse(TEXT("the authored-column expansion graph is valid"), Plan.HasErrors());
	TestTrue(
		TEXT("a cramped authored column expands to the required clearance"),
		Middle->Position.X - Root->Position.X + PositionTolerance >= 300.0
	);
	TestTrue(
		TEXT("expanding an earlier rank does not consume the next generous authored gap"),
		FMath::IsNearlyEqual(Tail->Position.X - Middle->Position.X, 800.0, PositionTolerance)
	);
	TestTrue(
		TEXT("nearby event starts share one snapped start column without changing internal gaps"),
		FMath::IsNearlyEqual(Root->Position.X, ClusterPeer->Position.X, PositionTolerance)
	);
	TestTrue(TEXT("the preserved root column uses the coarse cell"), IsOnGrid(Root->Position.X, 50.0));
	TestTrue(TEXT("the expanded middle column uses the coarse cell"), IsOnGrid(Middle->Position.X, 50.0));
	TestTrue(TEXT("the preserved downstream column uses the coarse cell"), IsOnGrid(Tail->Position.X, 50.0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedVirtualRankSpacingTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.LongEdgeVirtualRanksRetainAuthoredSpacingEvidence",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedVirtualRankSpacingTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("VirtualRoot")), FVector2D{ 100.0, 100.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("CompactA")), FVector2D{ 250.0, 100.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("CompactB")), FVector2D{ 400.0, 100.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(MakeExecutionNode(TEXT("DistantTarget")), FVector2D{ 1900.0, 100.0 }));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Virtual.RootA"), TEXT("VirtualRoot"), TEXT("ExecOut"), TEXT("CompactA"), TEXT("ExecIn"), 0)
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Virtual.AB"), TEXT("CompactA"), TEXT("ExecOut"), TEXT("CompactB"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Virtual.BTarget"), TEXT("CompactB"), TEXT("ExecOut"), TEXT("DistantTarget"), TEXT("ExecIn")
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Virtual.Long"), TEXT("VirtualRoot"), TEXT("ExecOut"), TEXT("DistantTarget"), TEXT("ExecIn"), 1, EAlignmentPreference::None
	));

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.HorizontalSpacing = 160.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* Root = FindPlannedNode(Plan, TEXT("VirtualRoot"));
	const FPlannedEdgeRoute* LongRoute = FindPlannedRoute(Plan, TEXT("Virtual.Long"));
	if (Root == nullptr || LongRoute == nullptr || LongRoute->Waypoints.Num() != 2)
	{
		AddError(TEXT("preserved long-edge plan omitted its root or two virtual-rank waypoints"));
		return false;
	}

	TestFalse(TEXT("the preserved long-edge graph is valid"), Plan.HasErrors());
	TestEqual(TEXT("the long edge contributes two virtual ranks"), Plan.Statistics.VirtualNodeCount, 2);
	TestTrue(
		TEXT("the first virtual rank retains interpolated authored X evidence"),
		FMath::IsNearlyEqual(LongRoute->Waypoints[0].X - Root->Position.X, 400.0, PositionTolerance)
	);
	TestTrue(
		TEXT("the second virtual rank propagates that preserved column spacing"),
		FMath::IsNearlyEqual(LongRoute->Waypoints[1].X - Root->Position.X, 800.0, PositionTolerance)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutCrossIslandDataBandTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.DataOnlyConnectionDoesNotFlattenEventBands",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutCrossIslandDataBandTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot Snapshot = MakePreservedEventIslandsGraph(ECrossIslandDataEdge::Add);
	const FLayoutSettings Settings = MakePreserveAuthoredSettings();
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* UpperRoot = FindPlannedNode(Plan, TEXT("ZUpperRoot"));
	const FPlannedNodePosition* LowerRoot = FindPlannedNode(Plan, TEXT("ALowerRoot"));
	if (UpperRoot == nullptr || LowerRoot == nullptr)
	{
		AddError(TEXT("cross-island data plan omitted an event root"));
		return false;
	}

	TestFalse(TEXT("the cross-island data graph is valid"), Plan.HasErrors());
	TestEqual(TEXT("the data-only cross-link is accepted"), Plan.Statistics.AcceptedDataEdgeCount, 1);
	TestEqual(TEXT("data-only connectivity does not merge execution islands"), Plan.Statistics.ComponentCount, 2);
	TestNotEqual(
		TEXT("data-only connectivity preserves distinct components"), UpperRoot->ComponentIndex, LowerRoot->ComponentIndex
	);
	TestTrue(TEXT("the upper authored band remains anchored"), NearlyEqual(UpperRoot->Position, { 150.0, 100.0 }));
	TestTrue(TEXT("the lower authored band remains anchored"), NearlyEqual(LowerRoot->Position, { 150.0, 700.0 }));
	TestTrue(
		TEXT("the cross-island data wire does not flatten the bands"),
		LowerRoot->Position.Y - UpperRoot->Position.Y >= 600.0 - PositionTolerance
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedCoarseColumnsTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.CoarseColumnsUseWidestNodeAndFullCellGap",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedCoarseColumnsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot Root = MakeNode(TEXT("ColumnRoot"), ENodePurity::Impure, FVector2D{ 125.0, 100.0 });
	Root.Ports.Add(MakePort(TEXT("ExecIn"), EPortDirection::Input, EPortKind::Execution, 24.0));
	Root.Ports.Add(
		MakePort(TEXT("ToNarrow"), EPortDirection::Output, EPortKind::Execution, 32.0, 0, EPortPreference::Preferred)
	);
	Root.Ports.Add(MakePort(TEXT("ToWide"), EPortDirection::Output, EPortKind::Execution, 72.0, 1));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(Root), FVector2D{ 100.0, 100.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("NarrowRankOne"), 24.0, 32.0, FVector2D{ 90.0, 72.0 }), FVector2D{ 350.0, 100.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("WideRankOne"), 24.0, 56.0, FVector2D{ 260.0, 112.0 }), FVector2D{ 350.0, 350.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("ColumnTail"), 24.0, 32.0, FVector2D{ 110.0, 80.0 }), FVector2D{ 800.0, 350.0 }
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Root-Narrow"), TEXT("ColumnRoot"), TEXT("ToNarrow"), TEXT("NarrowRankOne"), TEXT("ExecIn"), 0, EAlignmentPreference::None
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Root-Wide"), TEXT("ColumnRoot"), TEXT("ToWide"), TEXT("WideRankOne"), TEXT("ExecIn"), 1, EAlignmentPreference::None
	));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("Wide-Tail"), TEXT("WideRankOne"), TEXT("ExecOut"), TEXT("ColumnTail"), TEXT("ExecIn"))
	);

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.HorizontalSpacing = 1.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* RootPlan = FindPlannedNode(Plan, TEXT("ColumnRoot"));
	const FPlannedNodePosition* Narrow = FindPlannedNode(Plan, TEXT("NarrowRankOne"));
	const FPlannedNodePosition* Wide = FindPlannedNode(Plan, TEXT("WideRankOne"));
	const FPlannedNodePosition* Tail = FindPlannedNode(Plan, TEXT("ColumnTail"));
	if (RootPlan == nullptr || Narrow == nullptr || Wide == nullptr || Tail == nullptr)
	{
		AddError(TEXT("coarse-column plan omitted a required node"));
		return false;
	}

	TestFalse(TEXT("the coarse-column graph is valid"), Plan.HasErrors());
	for (const FPlannedNodePosition* Node : { RootPlan, Narrow, Wide, Tail })
	{
		TestTrue(
			*FString::Printf(TEXT("node '%s' X uses the layout cell"), *Node->Node.Value),
			IsOnGrid(Node->Position.X, Settings.LayoutCellSize)
		);
	}
	TestTrue(
		TEXT("same-rank nodes share one coarse column"),
		FMath::IsNearlyEqual(Narrow->Position.X, Wide->Position.X, PositionTolerance)
	);
	TestTrue(
		TEXT("rank one leaves a full cell after the root"),
		Narrow->Position.X + PositionTolerance >= RootPlan->Position.X + 125.0 + Settings.LayoutCellSize
	);
	TestTrue(
		TEXT("rank two clears the widest rank-one node plus a full cell"),
		Tail->Position.X + PositionTolerance >= Wide->Position.X + 260.0 + Settings.LayoutCellSize
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutVisibleMajorGridColumnsTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.VisibleMajorGridColumns",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutVisibleMajorGridColumnsTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	TestEqual(
		TEXT("the former 50-unit request expands to one visible 16-by-8 major square"),
		ResolveMajorGridAlignedCellSize(50.0, 16.0, 8.0),
		128.0
	);
	TestEqual(
		TEXT("an exact visible major-grid request remains unchanged"), ResolveMajorGridAlignedCellSize(128.0, 16.0, 8.0), 128.0
	);

	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("FunctionEntry"), 32.0, 37.0, FVector2D{ 224.0, 80.0 }), FVector2D::ZeroVector
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("FunctionResult"), 13.0, 32.0, FVector2D{ 174.0, 96.0 }), FVector2D{ 256.0, 24.0 }
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Entry-Result"), TEXT("FunctionEntry"), TEXT("ExecOut"), TEXT("FunctionResult"), TEXT("ExecIn")
	));

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.LayoutCellSize = 128.0;
	Settings.HorizontalSpacing = 160.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* Entry = FindPlannedNode(Plan, TEXT("FunctionEntry"));
	const FPlannedNodePosition* Result = FindPlannedNode(Plan, TEXT("FunctionResult"));
	if (Entry == nullptr || Result == nullptr)
	{
		AddError(TEXT("visible-major-grid plan omitted a function boundary node"));
		return false;
	}

	TestFalse(TEXT("the two-node function plan is valid"), Plan.HasErrors());
	TestTrue(TEXT("the function entry starts on a visible major-grid rule"), IsOnGrid(Entry->Position.X, 128.0));
	TestTrue(TEXT("the return node starts on a visible major-grid rule"), IsOnGrid(Result->Position.X, 128.0));
	TestTrue(
		TEXT("the return leaves the configured clearance after the entry"),
		Result->Position.X + PositionTolerance >= Entry->Position.X + 224.0 + Settings.HorizontalSpacing
	);
	TestTrue(
		TEXT("the execution pins remain exactly straight"),
		FMath::IsNearlyEqual(Entry->Position.Y + 37.0, Result->Position.Y + 13.0, PositionTolerance)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedExecutionPinAlignmentTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.ExecutionPinAlignmentBeatsNodeYGrid",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedExecutionPinAlignmentTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("AlignSource"), 13.0, 37.0, FVector2D{ 125.0, 80.0 }), FVector2D{ 100.0, 100.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("AlignTarget"), 13.0, 37.0, FVector2D{ 125.0, 80.0 }), FVector2D{ 400.0, 150.0 }
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Align.Execution"), TEXT("AlignSource"), TEXT("ExecOut"), TEXT("AlignTarget"), TEXT("ExecIn")
	));
	const FLayoutSettings Settings = MakePreserveAuthoredSettings();
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* Source = FindPlannedNode(Plan, TEXT("AlignSource"));
	const FPlannedNodePosition* Target = FindPlannedNode(Plan, TEXT("AlignTarget"));
	if (Source == nullptr || Target == nullptr)
	{
		AddError(TEXT("execution-alignment plan omitted a required node"));
		return false;
	}

	TestTrue(
		TEXT("the alignment block anchor remains on the 50-unit layout cell"),
		IsOnGrid(Source->Position.Y, Settings.LayoutCellSize)
	);
	TestTrue(
		TEXT("preferred execution pins align exactly"),
		FMath::IsNearlyEqual(Source->Position.Y + 37.0, Target->Position.Y + 13.0, PositionTolerance)
	);
	TestFalse(
		TEXT("the target top may leave the coarse layout cell for exact pin alignment"),
		IsOnGrid(Target->Position.Y, Settings.LayoutCellSize)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedProviderLocalityTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.ProviderUpperLowerGroupingAndLocality",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedProviderLocalityTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot Consumer = MakeExecutionNode(TEXT("ProviderConsumer"), 40.0, 40.0, FVector2D{ 160.0, 160.0 });
	Consumer.Ports.Add(MakePort(TEXT("UpperValue"), EPortDirection::Input, EPortKind::Data, 30.0, 0));
	Consumer.Ports.Add(MakePort(TEXT("LowerValue"), EPortDirection::Input, EPortKind::Data, 130.0, 1));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(Consumer), FVector2D{ 600.0, 400.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("ZUpperProvider"), 24.0, FVector2D{ 100.0, 60.0 }), FVector2D{ 400.0, 300.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("ALowerProvider"), 24.0, FVector2D{ 100.0, 60.0 }), FVector2D{ 400.0, 650.0 }
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("Upper.Provider"), TEXT("ZUpperProvider"), TEXT("ValueOut"), TEXT("ProviderConsumer"), TEXT("UpperValue")
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("Lower.Provider"), TEXT("ALowerProvider"), TEXT("ValueOut"), TEXT("ProviderConsumer"), TEXT("LowerValue")
	));

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.PureNodeHorizontalSpacing = 90.0;
	Settings.PureNodeVerticalSpacing = 50.0;
	Settings.CollisionClearance = 0.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* ConsumerPlan = FindPlannedNode(Plan, TEXT("ProviderConsumer"));
	const FPlannedNodePosition* Upper = FindPlannedNode(Plan, TEXT("ZUpperProvider"));
	const FPlannedNodePosition* Lower = FindPlannedNode(Plan, TEXT("ALowerProvider"));
	if (ConsumerPlan == nullptr || Upper == nullptr || Lower == nullptr)
	{
		AddError(TEXT("provider-locality plan omitted a required node"));
		return false;
	}

	const double UpperGap = ConsumerPlan->Position.X - (Upper->Position.X + 100.0);
	const double LowerGap = ConsumerPlan->Position.X - (Lower->Position.X + 100.0);
	TestTrue(
		TEXT("the authored upper provider remains above its consumer"),
		Upper->Position.Y + 60.0 <= ConsumerPlan->Position.Y + PositionTolerance
	);
	TestTrue(
		TEXT("the authored lower provider remains below its consumer"),
		Lower->Position.Y + PositionTolerance >= ConsumerPlan->Position.Y + 160.0
	);
	TestTrue(TEXT("semantic input order wins over reverse lexical provider keys"), Upper->Position.Y < Lower->Position.Y);
	TestTrue(TEXT("the upper provider Y uses the 50-unit layout cell"), IsOnGrid(Upper->Position.Y, Settings.LayoutCellSize));
	TestTrue(TEXT("the lower provider Y uses the 50-unit layout cell"), IsOnGrid(Lower->Position.Y, Settings.LayoutCellSize));
	TestTrue(
		TEXT("providers remain grouped in one local input column"),
		FMath::IsNearlyEqual(Upper->Position.X, Lower->Position.X, PositionTolerance)
	);
	TestTrue(TEXT("the upper provider honors configured input-side clearance"), UpperGap + PositionTolerance >= 90.0);
	TestTrue(TEXT("the lower provider honors configured input-side clearance"), LowerGap + PositionTolerance >= 90.0);
	TestTrue(TEXT("the upper provider remains local to its consumer"), UpperGap <= 100.0 + PositionTolerance);
	TestTrue(TEXT("the lower provider remains local to its consumer"), LowerGap <= 100.0 + PositionTolerance);
	TestEqual(TEXT("the upper provider stays in the consumer island"), Upper->ComponentIndex, ConsumerPlan->ComponentIndex);
	TestEqual(TEXT("the lower provider stays in the consumer island"), Lower->ComponentIndex, ConsumerPlan->ComponentIndex);
	TestAllNodePairsDoNotOverlap(*this, TEXT("preserved provider locality"), Snapshot, Plan);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedProviderColumnWidthTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.ProviderColumnUsesWidestNode",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedProviderColumnWidthTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot Root = MakeNode(TEXT("ProviderColumnRoot"), ENodePurity::Impure, FVector2D{ 120.0, 100.0 });
	Root.Ports.Add(MakePort(TEXT("ExecIn"), EPortDirection::Input, EPortKind::Execution, 24.0));
	Root.Ports.Add(
		MakePort(TEXT("ToUpper"), EPortDirection::Output, EPortKind::Execution, 32.0, 0, EPortPreference::Preferred)
	);
	Root.Ports.Add(MakePort(TEXT("ToLower"), EPortDirection::Output, EPortKind::Execution, 72.0, 1));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(Root), FVector2D{ 100.0, 500.0 }));

	FNodeSnapshot UpperConsumer = MakeExecutionNode(TEXT("UpperColumnConsumer"), 24.0, 24.0, FVector2D{ 160.0, 140.0 });
	UpperConsumer.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 70.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(UpperConsumer), FVector2D{ 600.0, 350.0 }));
	FNodeSnapshot LowerConsumer = MakeExecutionNode(TEXT("LowerColumnConsumer"), 24.0, 24.0, FVector2D{ 160.0, 140.0 });
	LowerConsumer.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 70.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(LowerConsumer), FVector2D{ 600.0, 750.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("NarrowColumnProvider"), 24.0, FVector2D{ 100.0, 60.0 }), FVector2D{ 350.0, 250.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("WideColumnProvider"), 24.0, FVector2D{ 200.0, 60.0 }), FVector2D{ 300.0, 850.0 }
	));

	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Root-Upper"), TEXT("ProviderColumnRoot"), TEXT("ToUpper"), TEXT("UpperColumnConsumer"), TEXT("ExecIn"), 0, EAlignmentPreference::None
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Root-Lower"), TEXT("ProviderColumnRoot"), TEXT("ToLower"), TEXT("LowerColumnConsumer"), TEXT("ExecIn"), 1, EAlignmentPreference::None
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("Narrow-Upper"), TEXT("NarrowColumnProvider"), TEXT("ValueOut"), TEXT("UpperColumnConsumer"), TEXT("ValueIn")
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("Wide-Lower"), TEXT("WideColumnProvider"), TEXT("ValueOut"), TEXT("LowerColumnConsumer"), TEXT("ValueIn")
	));

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.PureNodeHorizontalSpacing = 90.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* Narrow = FindPlannedNode(Plan, TEXT("NarrowColumnProvider"));
	const FPlannedNodePosition* Wide = FindPlannedNode(Plan, TEXT("WideColumnProvider"));
	const FPlannedNodePosition* UpperConsumerPlan = FindPlannedNode(Plan, TEXT("UpperColumnConsumer"));
	if (Narrow == nullptr || Wide == nullptr || UpperConsumerPlan == nullptr)
	{
		AddError(TEXT("provider-column plan omitted a provider"));
		return false;
	}

	TestFalse(TEXT("the provider-column graph is valid"), Plan.HasErrors());
	TestTrue(
		TEXT("same-rank providers share the X column defined by the widest provider"),
		FMath::IsNearlyEqual(Narrow->Position.X, Wide->Position.X, PositionTolerance)
	);
	TestTrue(TEXT("the shared provider column uses the coarse cell"), IsOnGrid(Narrow->Position.X, 50.0));
	TestTrue(
		TEXT("the widest provider leaves the configured clearance before the consumer column"),
		UpperConsumerPlan->Position.X - (Wide->Position.X + 200.0) + PositionTolerance >= 90.0
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPureTreeUpstreamDirectionTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.PureTreeNeverMovesBehindImpureUpstreamSource",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPureTreeUpstreamDirectionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot Source = MakeExecutionNode(TEXT("ImpureSource"), 20.0, 20.0, FVector2D{ 100.0, 80.0 });
	Source.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 56.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(Source), FVector2D{ 100.0, 100.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("ExecSpacerOne"), 20.0, 20.0, FVector2D{ 100.0, 80.0 }), FVector2D{ 250.0, 100.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakeExecutionNode(TEXT("ExecSpacerTwo"), 20.0, 20.0, FVector2D{ 100.0, 80.0 }), FVector2D{ 400.0, 100.0 }
	));
	FNodeSnapshot Consumer = MakeExecutionNode(TEXT("ImpureConsumer"), 20.0, 20.0, FVector2D{ 140.0, 96.0 });
	Consumer.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 64.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(Consumer), FVector2D{ 550.0, 100.0 }));

	FNodeSnapshot PureA = MakeNode(TEXT("PureA"), ENodePurity::Pure, FVector2D{ 80.0, 60.0 });
	PureA.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 20.0));
	PureA.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 40.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(PureA), FVector2D{ -200.0, 300.0 }));
	FNodeSnapshot PureB = MakeNode(TEXT("PureB"), ENodePurity::Pure, FVector2D{ 80.0, 60.0 });
	PureB.Ports.Add(MakePort(TEXT("ValueIn"), EPortDirection::Input, EPortKind::Data, 20.0));
	PureB.Ports.Add(MakePort(TEXT("ValueOut"), EPortDirection::Output, EPortKind::Data, 40.0));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(PureB), FVector2D{ -50.0, 400.0 }));

	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("Source-SpacerOne"), TEXT("ImpureSource"), TEXT("ExecOut"), TEXT("ExecSpacerOne"), TEXT("ExecIn")
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("SpacerOne-SpacerTwo"), TEXT("ExecSpacerOne"), TEXT("ExecOut"), TEXT("ExecSpacerTwo"), TEXT("ExecIn")
	));
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("SpacerTwo-Consumer"), TEXT("ExecSpacerTwo"), TEXT("ExecOut"), TEXT("ImpureConsumer"), TEXT("ExecIn")
	));
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("Source-PureA"), TEXT("ImpureSource"), TEXT("ValueOut"), TEXT("PureA"), TEXT("ValueIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("PureA-PureB"), TEXT("PureA"), TEXT("ValueOut"), TEXT("PureB"), TEXT("ValueIn"))
	);
	Snapshot.DataEdges.Add(
		MakeDataEdge(TEXT("PureB-Consumer"), TEXT("PureB"), TEXT("ValueOut"), TEXT("ImpureConsumer"), TEXT("ValueIn"))
	);

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.PureNodeHorizontalSpacing = 50.0;
	Settings.CollisionClearance = 0.0;
	const FLayoutPlan Plan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* SourcePlan = FindPlannedNode(Plan, TEXT("ImpureSource"));
	const FPlannedNodePosition* PureAPlan = FindPlannedNode(Plan, TEXT("PureA"));
	const FPlannedNodePosition* PureBPlan = FindPlannedNode(Plan, TEXT("PureB"));
	const FPlannedNodePosition* ConsumerPlan = FindPlannedNode(Plan, TEXT("ImpureConsumer"));
	if (SourcePlan == nullptr || PureAPlan == nullptr || PureBPlan == nullptr || ConsumerPlan == nullptr)
	{
		AddError(TEXT("upstream pure-tree plan omitted a required node"));
		return false;
	}

	TestTrue(
		TEXT("the first pure node moves ahead of its impure source by one full cell"),
		PureAPlan->Position.X + PositionTolerance >= SourcePlan->Position.X + 100.0 + 50.0
	);
	TestTrue(
		TEXT("the second pure node follows the first by one full cell"),
		PureBPlan->Position.X + PositionTolerance >= PureAPlan->Position.X + 80.0 + 50.0
	);
	TestTrue(
		TEXT("the pure tree remains on the input side of its consumer when space permits"),
		PureBPlan->Position.X + 80.0 + 50.0 <= ConsumerPlan->Position.X + PositionTolerance
	);
	TestAllNodePairsDoNotOverlap(*this, TEXT("upstream pure-tree direction"), Snapshot, Plan);
	return true;
}

FGraphSnapshot UsePlanAsAuthoredSnapshot(const FGraphSnapshot& Snapshot, const FLayoutPlan& Plan)
{
	FGraphSnapshot Result = Snapshot;
	for (FNodeSnapshot& Node : Result.Nodes)
	{
		const FPlannedNodePosition* Planned = FindPlannedNode(Plan, *Node.Key.Value);
		if (Planned == nullptr) { continue; }
		Node.OriginalPosition = Planned->Position;
		Node.bHasOriginalPosition = true;
	}
	return Result;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservedProviderStackFixedPointTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.ProviderStackOrderAndFixedPoint",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservedProviderStackFixedPointTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FGraphSnapshot Snapshot;
	FNodeSnapshot Consumer = MakeExecutionNode(TEXT("StackConsumer"), 40.0, 40.0, FVector2D{ 160.0, 150.0 });
	Consumer.Ports.Add(MakePort(TEXT("FirstValue"), EPortDirection::Input, EPortKind::Data, 30.0, 0));
	Consumer.Ports.Add(MakePort(TEXT("SecondValue"), EPortDirection::Input, EPortKind::Data, 70.0, 1));
	Consumer.Ports.Add(MakePort(TEXT("ThirdValue"), EPortDirection::Input, EPortKind::Data, 100.0, 2));
	Consumer.Ports.Add(MakePort(TEXT("FourthValue"), EPortDirection::Input, EPortKind::Data, 125.0, 3));
	Snapshot.Nodes.Add(WithOriginalPosition(MoveTemp(Consumer), FVector2D{ 600.0, 400.0 }));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("FirstProvider"), 24.0, FVector2D{ 100.0, 80.0 }), FVector2D{ 400.0, 250.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("SecondProvider"), 24.0, FVector2D{ 100.0, 120.0 }), FVector2D{ 400.0, 330.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("ThirdProvider"), 24.0, FVector2D{ 100.0, 100.0 }), FVector2D{ 400.0, 580.0 }
	));
	Snapshot.Nodes.Add(WithOriginalPosition(
		MakePureProvider(TEXT("FourthProvider"), 24.0, FVector2D{ 100.0, 150.0 }), FVector2D{ 400.0, 620.0 }
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("First.Provider"), TEXT("FirstProvider"), TEXT("ValueOut"), TEXT("StackConsumer"), TEXT("FirstValue")
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("Second.Provider"), TEXT("SecondProvider"), TEXT("ValueOut"), TEXT("StackConsumer"), TEXT("SecondValue")
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("Third.Provider"), TEXT("ThirdProvider"), TEXT("ValueOut"), TEXT("StackConsumer"), TEXT("ThirdValue")
	));
	Snapshot.DataEdges.Add(MakeDataEdge(
		TEXT("Fourth.Provider"), TEXT("FourthProvider"), TEXT("ValueOut"), TEXT("StackConsumer"), TEXT("FourthValue")
	));

	FLayoutSettings Settings = MakePreserveAuthoredSettings();
	Settings.PureNodeHorizontalSpacing = 90.0;
	Settings.PureNodeVerticalSpacing = 50.0;
	Settings.CollisionClearance = 0.0;
	const FLayoutPlan FirstPlan = BuildLayout(Snapshot, Settings);
	const FPlannedNodePosition* FirstProvider = FindPlannedNode(FirstPlan, TEXT("FirstProvider"));
	const FPlannedNodePosition* SecondProvider = FindPlannedNode(FirstPlan, TEXT("SecondProvider"));
	const FPlannedNodePosition* ThirdProvider = FindPlannedNode(FirstPlan, TEXT("ThirdProvider"));
	const FPlannedNodePosition* FourthProvider = FindPlannedNode(FirstPlan, TEXT("FourthProvider"));
	const FPlannedNodePosition* StackConsumer = FindPlannedNode(FirstPlan, TEXT("StackConsumer"));
	if (FirstProvider == nullptr || SecondProvider == nullptr || ThirdProvider == nullptr || FourthProvider == nullptr
		|| StackConsumer == nullptr)
	{
		AddError(TEXT("provider-stack plan omitted a provider"));
		return false;
	}

	TestFalse(TEXT("the provider-stack graph is valid"), FirstPlan.HasErrors());
	TestTrue(
		TEXT("same-side provider order follows consumer input order"),
		FirstProvider->Position.Y < SecondProvider->Position.Y
	);
	TestTrue(
		TEXT("lower provider order follows consumer input order"), ThirdProvider->Position.Y < FourthProvider->Position.Y
	);
	TestTrue(
		TEXT("upper providers stay above the consumer after collision resolution"),
		SecondProvider->Position.Y + 120.0 + 50.0 <= StackConsumer->Position.Y + PositionTolerance
	);
	TestTrue(
		TEXT("lower providers stay below the consumer after collision resolution"),
		ThirdProvider->Position.Y + PositionTolerance >= StackConsumer->Position.Y + 150.0 + 50.0
	);
	TestAllNodePairsDoNotOverlap(*this, TEXT("stable provider stack"), Snapshot, FirstPlan);
	const FGraphSnapshot FixedPointSnapshot = UsePlanAsAuthoredSnapshot(Snapshot, FirstPlan);
	PlansMatch(
		*this, TEXT("provider-stack fixed point"), FirstPlan, BuildLayout(FixedPointSnapshot, Settings), EDisplacementCheck::Skip
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutPreservationDeterminismIdempotenceTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Preservation.DeterministicAndIdempotentFixedPoint",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2LayoutPreservationDeterminismIdempotenceTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot Snapshot = MakePreservedEventIslandsGraph(ECrossIslandDataEdge::Add);
	const FLayoutSettings Settings = MakePreserveAuthoredSettings();
	const FLayoutPlan CanonicalPlan = BuildLayout(Snapshot, Settings);
	TestFalse(TEXT("the canonical preservation graph is valid"), CanonicalPlan.HasErrors());

	FGraphSnapshot ReversedSnapshot = Snapshot;
	ReverseSnapshotInsertion(ReversedSnapshot);
	PlansMatch(*this, TEXT("preservation reversed insertion"), CanonicalPlan, BuildLayout(ReversedSnapshot, Settings));
	for (uint32 Seed = 1; Seed <= 4; ++Seed)
	{
		FGraphSnapshot ShuffledSnapshot = Snapshot;
		ShuffleSnapshotInsertion(ShuffledSnapshot, Seed * 0x27d4eb2dU);
		PlansMatch(
			*this,
			FString::Printf(TEXT("preservation shuffle seed %u"), Seed),
			CanonicalPlan,
			BuildLayout(ShuffledSnapshot, Settings)
		);
	}

	const FGraphSnapshot FixedPointSnapshot = UsePlanAsAuthoredSnapshot(Snapshot, CanonicalPlan);
	PlansMatch(
		*this, TEXT("preservation fixed point"), CanonicalPlan, BuildLayout(FixedPointSnapshot, Settings), EDisplacementCheck::Skip
	);
	return true;
}

FGraphSnapshot MakeLongEdgeGraph()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("LongA")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("LongB")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("LongC")));
	Snapshot.Nodes.Add(MakeExecutionNode(TEXT("LongD")));
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("A-B"), TEXT("LongA"), TEXT("ExecOut"), TEXT("LongB"), TEXT("ExecIn"), 0)
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("B-C"), TEXT("LongB"), TEXT("ExecOut"), TEXT("LongC"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(
		MakeExecutionEdge(TEXT("C-D"), TEXT("LongC"), TEXT("ExecOut"), TEXT("LongD"), TEXT("ExecIn"))
	);
	Snapshot.ExecutionEdges.Add(MakeExecutionEdge(
		TEXT("A-D-Long"), TEXT("LongA"), TEXT("ExecOut"), TEXT("LongD"), TEXT("ExecIn"), 1, EAlignmentPreference::None
	));
	return Snapshot;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2LayoutRepeatedBuildTest,
	"Project.Unit Tests.GraphFormatter.K2Layout.Idempotence.RepeatedBuild",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

[[nodiscard]]
FGraphSnapshot WithRoughAuthoredLongEdgeLayout(FGraphSnapshot Snapshot)
{
	const TMap<FString, FVector2D> Rough = {
		{ TEXT("LongA"), FVector2D{ 0.0, 0.0 }     },
		{ TEXT("LongB"), FVector2D{ 300.0, 40.0 }  },
		{ TEXT("LongC"), FVector2D{ 600.0, -20.0 } },
		{ TEXT("LongD"), FVector2D{ 900.0, 10.0 }  },
	};
	for (FNodeSnapshot& Node : Snapshot.Nodes)
	{
		if (const FVector2D* Position = Rough.Find(Node.Key.Value))
		{
			Node = WithOriginalPosition(MoveTemp(Node), *Position);
		}
	}
	return Snapshot;
}

bool FK2LayoutRepeatedBuildTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FGraphSnapshot Snapshot = WithRoughAuthoredLongEdgeLayout(MakeLongEdgeGraph());
	for (const ELayoutMode Mode : { ELayoutMode::PreserveAuthored, ELayoutMode::Reflow })
	{
		const FString Context = Mode == ELayoutMode::PreserveAuthored ? TEXT("preserve") : TEXT("reflow");
		FLayoutSettings Settings;
		Settings.LayoutMode = Mode;
		const FLayoutPlan First = BuildLayout(Snapshot, Settings);
		const FLayoutPlan Second = BuildLayout(UsePlanAsAuthoredSnapshot(Snapshot, First), Settings);
		TestFalse(*(Context + TEXT(": long-edge graph is valid")), First.HasErrors());
		TestTrue(*(Context + TEXT(": long edge introduces virtual layout vertices")), First.Statistics.VirtualNodeCount > 0);
		const FPlannedEdgeRoute* LongRoute = FindPlannedRoute(First, TEXT("A-D-Long"));
		TestNotNull(*(Context + TEXT(": long edge receives a deterministic route")), LongRoute);
		if (LongRoute != nullptr)
		{
			TestEqual(
				*(Context + TEXT(": rank-three long edge has two intermediate waypoints")), LongRoute->Waypoints.Num(), 2
			);
		}
		PlansMatch(*this, Context + TEXT(": formatting its own output"), First, Second, EDisplacementCheck::Skip);
	}
	return true;
}
} // namespace
} // namespace GraphFormatter::K2Layout::Tests

#endif
