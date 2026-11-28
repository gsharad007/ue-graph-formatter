/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2GraphFormatter.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "FormatterSettings.h"
#include "GameFramework/Actor.h"
#include "GraphFormattingStyle.h"
#include "HAL/IConsoleManager.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2LayoutCore.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Knot.h"
#include "Kismet/KismetStringLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Algo/Reverse.h"
#include "Misc/ScopeExit.h"
#include "Tests/K2DocumentLayoutFixtures.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

/**
 * Acceptance tests for Docs/FORMATTING_STYLES.md, written before the rewrite and run against the
 * current implementation. Assertions that fail record where the current formatter breaks the
 * contract; they are not regressions of this file.
 */
namespace GraphFormatter::K2::Tests::StyleContract
{
namespace
{
constexpr double Cell = 128.0;

/** Everything a format may change, keyed by node object name so it survives comparison. */
struct FGraphState
{
	TMap<FString, FIntPoint> Positions;
	TMap<FString, FIntRect> Comments;
	TSet<FString> Links;
	int32 NodeCount = 0;
	int32 KnotCount = 0;
	bool bDirty = false;
};

[[nodiscard]]
FGraphState Capture(const UEdGraph& Graph)
{
	FGraphState State;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = Pointer.Get();
		if (Node == nullptr) { continue; }
		++State.NodeCount;
		State.KnotCount += Node->IsA<UK2Node_Knot>() ? 1 : 0;
		State.Positions.Add(Node->GetName(), FIntPoint(Node->NodePosX, Node->NodePosY));
		if (Node->IsA<UEdGraphNode_Comment>())
		{
			State.Comments.Add(
				Node->GetName(),
				FIntRect(Node->NodePosX, Node->NodePosY, Node->NodePosX + Node->NodeWidth, Node->NodePosY + Node->NodeHeight)
			);
		}
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* Linked : Pin->LinkedTo)
			{
				if (Linked == nullptr) { continue; }
				State.Links.Add(
					FString::Printf(
						TEXT("%s.%s->%s.%s"),
						*Node->GetName(),
						*Pin->PinName.ToString(),
						*Linked->GetOwningNode()->GetName(),
						*Linked->PinName.ToString()
					)
				);
			}
		}
	}
	const UPackage* Package = Graph.GetOutermost();
	State.bDirty = Package != nullptr && Package->IsDirty();
	return State;
}

[[nodiscard]]
int32 UndoQueueLength()
{ return GEditor != nullptr && GEditor->Trans != nullptr ? GEditor->Trans->GetQueueLength() : INDEX_NONE; }

[[nodiscard]]
UFormatterSettings* MakeSettings()
{
	UFormatterSettings* Settings = NewObject<UFormatterSettings>(GetTransientPackage());
	Settings->bEnableK2Formatter = true;
	Settings->bUseProjectFormattingStyle = true;
	Settings->bEnableHybridGridSnap = true;
	Settings->K2LayoutMode = EGraphFormatterK2LayoutMode::FullReflow;
	Settings->K2LayoutCellSize = static_cast<int32>(Cell);
	Settings->K2OrderingSweeps = 8;
	Settings->K2RoutingPlanningWorkBudget = 1000000;
	Settings->K2HorizontalSpacing = 160;
	Settings->K2VerticalSpacing = 96;
	Settings->K2BranchSpacing = 96;
	Settings->K2ComponentSpacing = 256;
	Settings->K2PureHorizontalSpacing = 80;
	Settings->K2PureVerticalSpacing = 48;
	Settings->K2CommentPadding = 64;
	Settings->K2ObstacleClearance = 48;
	Settings->K2RoutingChannelSpacing = 32;
	Settings->K2MaxGeneratedKnots = 6;
	Settings->K2LongDataWireRankThreshold = 3;
	Settings->bRouteDataWires = true;
	return Settings;
}

/** A transient Actor Blueprint with an empty event graph. */
struct FFixture
{
	TStrongObjectPtr<UBlueprint> Blueprint;
	UEdGraph* Graph = nullptr;

	FFixture()
	{
		const FString PackageName = FString::Printf(
			TEXT("/Temp/GraphFormatterStyleContract/P_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)
		);
		UPackage* Package = CreatePackage(*PackageName);
		Package->SetFlags(RF_Transient);
		Blueprint.Reset(
			FKismetEditorUtilities::CreateBlueprint(
				AActor::StaticClass(),
				Package,
				TEXT("BP_StyleContract"),
				BPTYPE_Normal,
				UBlueprint::StaticClass(),
				UBlueprintGeneratedClass::StaticClass()
			)
		);
		Graph = Blueprint->UbergraphPages[0];
		for (UEdGraphNode* Existing : TArray<UEdGraphNode*>(Graph->Nodes))
		{
			Graph->RemoveNode(Existing);
		}
	}

	template<typename TNode>
	TNode* Place(TNode* Node, const FVector2D Position)
	{
		Node->NodePosX = FMath::RoundToInt(Position.X);
		Node->NodePosY = FMath::RoundToInt(Position.Y);
		return Node;
	}

	UK2Node_CustomEvent* AddEvent(const TCHAR* Name, const FVector2D Position)
	{
		FGraphNodeCreator<UK2Node_CustomEvent> Creator(*Graph);
		UK2Node_CustomEvent* Node = Creator.CreateNode(false);
		Node->CustomFunctionName = Name;
		Creator.Finalize();
		return Place(Node, Position);
	}

	UK2Node_CallFunction* AddCall(UClass* Library, const TCHAR* Function, const FVector2D Position)
	{
		FGraphNodeCreator<UK2Node_CallFunction> Creator(*Graph);
		UK2Node_CallFunction* Node = Creator.CreateNode(false);
		Node->SetFromFunction(Library->FindFunctionByName(Function));
		Creator.Finalize();
		return Place(Node, Position);
	}

	UEdGraphNode_Comment* AddComment(const FVector2D Position, const FVector2D Size)
	{
		FGraphNodeCreator<UEdGraphNode_Comment> Creator(*Graph);
		UEdGraphNode_Comment* Node = Creator.CreateNode(false);
		Creator.Finalize();
		Node->NodeWidth = FMath::RoundToInt(Size.X);
		Node->NodeHeight = FMath::RoundToInt(Size.Y);
		return Place(Node, Position);
	}

	bool Connect(UEdGraphNode& From, const FName FromPin, UEdGraphNode& To, const FName ToPin) const
	{
		UEdGraphPin* Output = From.FindPin(FromPin, EGPD_Output);
		UEdGraphPin* Input = To.FindPin(ToPin, EGPD_Input);
		return Output != nullptr && Input != nullptr && Graph->GetSchema()->TryCreateConnection(Output, Input);
	}

	/** Start -> PrintA -> PrintB -> PrintC, each print fed by a pure int-to-string, all scattered. */
	TArray<UEdGraphNode*> BuildChain()
	{
		TArray<UEdGraphNode*> Nodes;
		UK2Node_CustomEvent* Start = AddEvent(TEXT("Start"), FVector2D(900.0, 700.0));
		Nodes.Add(Start);
		UEdGraphNode* Previous = Start;
		const FVector2D PrintPositions[] = {
			{ 100.0,  300.0  },
            { 1500.0, -200.0 },
            { 400.0,  1200.0 }
		};
		const FVector2D InputPositions[] = {
			{ 1300.0, 900.0 },
            { -400.0, 100.0 },
            { 2000.0, 600.0 }
		};
		for (int32 Index = 0; Index < 3; ++Index)
		{
			UK2Node_CallFunction* Print =
				AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), PrintPositions[Index]);
			UK2Node_CallFunction* Input =
				AddCall(UKismetStringLibrary::StaticClass(), TEXT("Conv_IntToString"), InputPositions[Index]);
			Connect(*Previous, UEdGraphSchema_K2::PN_Then, *Print, UEdGraphSchema_K2::PN_Execute);
			Connect(*Input, UEdGraphSchema_K2::PN_ReturnValue, *Print, TEXT("InString"));
			Nodes.Add(Print);
			Nodes.Add(Input);
			Previous = Print;
		}
		return Nodes;
	}

	TSet<UEdGraphNode*> All() const
	{
		TSet<UEdGraphNode*> Scope;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph->Nodes)
		{
			if (UEdGraphNode* Node = Pointer.Get()) { Scope.Add(Node); }
		}
		return Scope;
	}

	FK2FormatResult Format(const TSet<UEdGraphNode*>& Scope, const bool bRouteWires) const
	{
		const TStrongObjectPtr<UFormatterSettings> Settings(MakeSettings());
		FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Graph);
		Geometry.Status = EGraphGeometrySnapshotStatus::Ready;
		return FK2GraphFormatter::Format(*Graph, Geometry, Scope, bRouteWires, *Settings.Get());
	}
};

/** Reports each kind of difference separately, so a failure says what changed. */
void ExpectSameState(FAutomationTestBase& Test, const TCHAR* Label, const FGraphState& Expected, const FGraphState& Actual)
{
	int32 Moved = 0;
	for (const TPair<FString, FIntPoint>& Position : Expected.Positions)
	{
		const FIntPoint* Now = Actual.Positions.Find(Position.Key);
		Moved += Now == nullptr || *Now != Position.Value ? 1 : 0;
	}
	int32 Resized = 0;
	for (const TPair<FString, FIntRect>& Comment : Expected.Comments)
	{
		const FIntRect* Now = Actual.Comments.Find(Comment.Key);
		Resized += Now == nullptr || *Now != Comment.Value ? 1 : 0;
	}
	Test.TestEqual(*FString::Printf(TEXT("%s: no node moved"), Label), Moved, 0);
	Test.TestEqual(*FString::Printf(TEXT("%s: no comment resized"), Label), Resized, 0);
	Test.TestEqual(*FString::Printf(TEXT("%s: node count"), Label), Actual.NodeCount, Expected.NodeCount);
	Test.TestEqual(*FString::Printf(TEXT("%s: reroute count"), Label), Actual.KnotCount, Expected.KnotCount);
	Test.TestTrue(
		*FString::Printf(TEXT("%s: links are exactly the same"), Label),
		Actual.Links.Num() == Expected.Links.Num() && Actual.Links.Includes(Expected.Links)
	);
	Test.TestEqual(*FString::Printf(TEXT("%s: dirty flag"), Label), Actual.bDirty, Expected.bDirty);
}

void Describe(FAutomationTestBase& Test, const TCHAR* Label, const FK2FormatResult& Result)
{
	Test.AddInfo(
		FString::Printf(
			TEXT("%s: status %d moved %d knots %d: %s"),
			Label,
			static_cast<int32>(Result.Status),
			Result.MovedNodeCount,
			Result.CreatedKnotCount,
			*Result.Message
		)
	);
}
} // namespace

// H3: a failure after earlier edits succeeded restores the pre-format graph before any Undo.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractAtomicFailureTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.Atomic.FailureRestoresBeforeUndo",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractAtomicFailureTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	IConsoleVariable* Inject =
		IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Test.InjectRerouteRestorationFailureAfterRoutes"));
	if (!TestNotNull(TEXT("fault injection is available"), Inject)) { return false; }
	ON_SCOPE_EXIT { Inject->Set(-1, ECVF_SetByCode); };

	// The failure follows the node moves. No end-to-end fixture installs a route yet, so rollback of
	// installed knots and relinked pins is covered by K2Routing.AppliedRouteRollsBackWithItsTransaction.
	Inject->Set(0, ECVF_SetByCode);
	FFixture Fixture;
	Fixture.BuildChain();
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);
	const FGraphState Before = Capture(*Fixture.Graph);
	const int32 QueueBefore = UndoQueueLength();
	const FK2FormatResult Result = Fixture.Format(Fixture.All(), true);
	Describe(*this, TEXT("injected failure"), Result);
	TestTrue(TEXT("the format reports failure"), Result.Status == EK2FormatStatus::LayoutFailed);
	TestEqual(TEXT("no Undo entry remains"), UndoQueueLength(), QueueBefore);
	ExpectSameState(*this, TEXT("after an injected failure, before Undo"), Before, Capture(*Fixture.Graph));
	return true;
}

// H3: a completed format is one Undo entry, and that Undo restores everything.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractUndoTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.Atomic.OneUndoRestores",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractUndoTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FFixture Fixture;
	Fixture.BuildChain();
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);
	const FGraphState Before = Capture(*Fixture.Graph);
	const int32 QueueBefore = UndoQueueLength();

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), true);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	TestEqual(TEXT("one Undo entry"), UndoQueueLength(), QueueBefore + 1);
	if (GEditor == nullptr) { return true; }
	GEditor->UndoTransaction();
	FGraphState After = Capture(*Fixture.Graph);
	// Undo does not clear the dirty flag in Unreal; that is outside the formatter's contract.
	After.bDirty = Before.bDirty;
	ExpectSameState(*this, TEXT("after one Undo"), Before, After);
	return true;
}

// H3: a no-op adds no Undo entry and leaves the dirty flag as it was, clean or already dirty.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractNoOpTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.Atomic.NoOpLeavesUndoAndDirtyFlag",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractNoOpTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FFixture Fixture;
	Fixture.BuildChain();
	Describe(*this, TEXT("first press"), Fixture.Format(Fixture.All(), true));
	for (const bool bDirty : { false, true })
	{
		const TCHAR* Label = bDirty ? TEXT("second press on a dirty package") : TEXT("second press on a clean package");
		Fixture.Graph->GetOutermost()->SetDirtyFlag(bDirty);
		const FGraphState Before = Capture(*Fixture.Graph);
		const int32 QueueBefore = UndoQueueLength();
		const FK2FormatResult Result = Fixture.Format(Fixture.All(), true);
		Describe(*this, Label, Result);
		TestEqual(*FString::Printf(TEXT("%s: no Undo entry"), Label), UndoQueueLength(), QueueBefore);
		ExpectSameState(*this, Label, Before, Capture(*Fixture.Graph));
	}
	return true;
}

// Stability on imperfect output: press two reads press one's output and must change nothing.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(
	FK2ContractImperfectStabilityTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.Stability.ImperfectOutput",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

void FK2ContractImperfectStabilityTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const TCHAR* Case : { TEXT("BlockedSelection"), TEXT("CommentCannotExcludeNode"), TEXT("WireOverKnotCap") })
	{
		OutBeautifiedNames.Add(Case);
		OutTestCommands.Add(Case);
	}
}

bool FK2ContractImperfectStabilityTest::RunTest(const FString& Parameters)
{
	FFixture Fixture;
	const TArray<UEdGraphNode*> Chain = Fixture.BuildChain();
	TSet<UEdGraphNode*> Scope = Fixture.All();
	FString Rules;
	UEdGraphNode* Blocker = nullptr;
	if (Parameters == TEXT("BlockedSelection"))
	{
		// Learn where the chain's first print lands, then put an unselected node exactly there.
		FFixture Probe;
		const TArray<UEdGraphNode*> ProbeChain = Probe.BuildChain();
		(void)Probe.Format(TSet<UEdGraphNode*>(ProbeChain), true);
		Blocker = Fixture.AddCall(
			UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(ProbeChain[1]->NodePosX, ProbeChain[1]->NodePosY)
		);
		Scope = TSet<UEdGraphNode*>(Chain);
	}
	else if (Parameters == TEXT("CommentCannotExcludeNode"))
	{
		// The comment holds Start and the last print; the middle print sits inside it unselected
		// by membership, so wrapping the members must either exclude it or report C1.
		const FVector2D Start(Chain[0]->NodePosX, Chain[0]->NodePosY);
		Chain[5]->NodePosX = Chain[0]->NodePosX + 320;
		Chain[5]->NodePosY = Chain[0]->NodePosY + 64;
		UEdGraphNode_Comment* Comment = Fixture.AddComment(Start - FVector2D(64.0), FVector2D(640.0, 320.0));
		Scope.Add(Comment);
	}
	else if (Parameters == TEXT("WireOverKnotCap"))
	{
		// A loop from the last print back to the first: the backward exec wire needs at least two
		// knots to go around the chain, so a one-knot cap cannot be met.
		Fixture.Connect(*Chain[5], UEdGraphSchema_K2::PN_Then, *Chain[1], UEdGraphSchema_K2::PN_Execute);
		Rules = TEXT("MaxRerouteKnotsPerWire = 1");
	}
	else
	{
		AddError(FString::Printf(TEXT("Unknown case '%s'."), *Parameters));
		return false;
	}
	const FGraphFormattingStyle::FScopedRuleOverride Override(Rules);
	const FIntPoint BlockerBefore = Blocker != nullptr ? FIntPoint(Blocker->NodePosX, Blocker->NodePosY) : FIntPoint();

	const FK2FormatResult First = Fixture.Format(Scope, true);
	Describe(*this, TEXT("press one"), First);
	for (const FString& Diagnostic : First.Diagnostics)
	{
		if (Diagnostic.Contains(TEXT("exceeding the configured limit")) || Diagnostic.Contains(TEXT("comment"))
			|| (Parameters == TEXT("WireOverKnotCap")
				&& (Diagnostic.StartsWith(TEXT("D:")) || Diagnostic.StartsWith(TEXT("E:")))))
		{
			AddInfo(FString::Printf(TEXT("press one diagnostic: %s"), *Diagnostic.Left(300)));
		}
	}
	if (Parameters == TEXT("BlockedSelection"))
	{
		TestEqual(TEXT("the unselected blocker never moves"), FIntPoint(Blocker->NodePosX, Blocker->NodePosY), BlockerBefore);
	}
	else if (Parameters == TEXT("CommentCannotExcludeNode"))
	{
		TestTrue(
			TEXT("press one completes the format (C1 is reported, not a refusal)"), First.Status == EK2FormatStatus::Formatted
		);
	}
	else if (Parameters == TEXT("WireOverKnotCap"))
	{
		TestTrue(
			TEXT("the fixture exercises the knot cap (a route needed more knots than allowed)"),
			First.Diagnostics.ContainsByPredicate([](const FString& Diagnostic)
												  { return Diagnostic.Contains(TEXT("exceeding the configured limit")); })
		);
	}
	const FGraphState AfterFirst = Capture(*Fixture.Graph);
	const int32 QueueAfterFirst = UndoQueueLength();
	const FK2FormatResult Second = Fixture.Format(Scope, true);
	Describe(*this, TEXT("press two"), Second);
	TestEqual(TEXT("press two adds no Undo entry"), UndoQueueLength(), QueueAfterFirst);
	ExpectSameState(*this, TEXT("press two"), AfterFirst, Capture(*Fixture.Graph));
	return true;
}
} // namespace GraphFormatter::K2::Tests::StyleContract

namespace GraphFormatter::K2Layout::StyleContractTests
{
using namespace DocumentRulesTests;

namespace
{
/**
 * Document independence fixture: two subsections in one lifecycle band (CustomA, CustomB) and a
 * shared input read by a statement in each. A third band (BeginPlay) anchors the document.
 */
[[nodiscard]]
FGraphSnapshot MakeIndependenceScenario()
{
	FGraphSnapshot Snapshot;
	Snapshot.Nodes.Add(MakeRoot(TEXT("BeginPlay"), EntryPointPriority::BeginPlay, FVector2D{ 0.0, 0.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("BeginBody"), FVector2D{ 400.0, 0.0 }));
	Snapshot.Nodes.Add(MakeRoot(TEXT("CustomA"), EntryPointPriority::Event, FVector2D{ 0.0, 600.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("ReadA"), FVector2D{ 400.0, 600.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeRoot(TEXT("CustomB"), EntryPointPriority::Event, FVector2D{ 0.0, 1200.0 }));
	Snapshot.Nodes.Add(MakeStatement(TEXT("ReadB"), FVector2D{ 400.0, 1200.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
	Snapshot.Nodes.Add(MakeProvider(TEXT("Shared"), FVector2D{ 300.0, 1000.0 }));
	AddExec(Snapshot, TEXT("BeginPlay"), 0, TEXT("BeginBody"));
	AddExec(Snapshot, TEXT("CustomA"), 0, TEXT("ReadA"));
	AddExec(Snapshot, TEXT("CustomB"), 0, TEXT("ReadB"));
	AddData(Snapshot, TEXT("Shared"), TEXT("ReadA"), 0);
	AddData(Snapshot, TEXT("Shared"), TEXT("ReadB"), 0);
	return Snapshot;
}

/** Deterministic scramble: every node gets another node's authored position, far apart. */
[[nodiscard]]
FGraphSnapshot WithShuffledPositions(FGraphSnapshot Snapshot)
{
	const int32 Count = Snapshot.Nodes.Num();
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const int32 From = (Index * 5 + 3) % Count;
		Snapshot.Nodes[Index].OriginalPosition = FVector2D(-700.0 * From, 900.0 * (Count - From));
		Snapshot.Nodes[Index].bHasOriginalPosition = true;
	}
	return Snapshot;
}

[[nodiscard]]
FGraphSnapshot WithReversedInsertionOrder(FGraphSnapshot Snapshot)
{
	Algo::Reverse(Snapshot.Nodes);
	Algo::Reverse(Snapshot.ExecutionEdges);
	Algo::Reverse(Snapshot.DataEdges);
	return Snapshot;
}
} // namespace

BEGIN_DEFINE_SPEC(
	FK2StyleContractIndependenceSpec,
	"Project.Unit Tests.GraphFormatter.StyleContract.DocumentIndependence",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)
void ExpectSamePositions(const TCHAR* Label, const FGraphSnapshot& Variant)
{
	const FGraphSnapshot Base = MakeIndependenceScenario();
	const FLayoutPlan Expected = BuildLayout(Base, MakeDocumentSettings());
	const FLayoutPlan Actual = BuildLayout(Variant, MakeDocumentSettings());
	TestFalse(TEXT("base plan has no errors"), Expected.HasErrors());
	TestFalse(TEXT("variant plan has no errors"), Actual.HasErrors());
	for (const FPlannedNodePosition& Node : Expected.Nodes)
	{
		const FPlannedNodePosition* Other = FindNode(Actual, *Node.Node.Value);
		TestTrue(
			*FString::Printf(
				TEXT("%s: %s is at (%.0f, %.0f), got (%.0f, %.0f)"),
				Label,
				*Node.Node.Value,
				Node.Position.X,
				Node.Position.Y,
				Other != nullptr ? Other->Position.X : 0.0,
				Other != nullptr ? Other->Position.Y : 0.0
			),
			Other != nullptr && Other->Position.Equals(Node.Position, Tolerance)
		);
	}
}
END_DEFINE_SPEC(FK2StyleContractIndependenceSpec)

void FK2StyleContractIndependenceSpec::Define()
{
	It(TEXT("Given shuffled authored positions when formatted then every node lands in the same place"),
	   [this]() { ExpectSamePositions(TEXT("shuffled"), WithShuffledPositions(MakeIndependenceScenario())); });

	It(TEXT("Given reversed node and edge insertion order when formatted then every node lands in the same place"),
	   [this]() { ExpectSamePositions(TEXT("reversed"), WithReversedInsertionOrder(MakeIndependenceScenario())); });

	It(TEXT("Given swapped authored order of two same-band roots when formatted then their order does not change"),
	   [this]()
	   {
		   FGraphSnapshot Swapped = MakeIndependenceScenario();
		   for (FNodeSnapshot& Node : Swapped.Nodes)
		   {
			   if (Node.Key.Value == TEXT("CustomA") || Node.Key.Value == TEXT("ReadA"))
			   {
				   Node.OriginalPosition.Y += 1200.0;
			   }
			   if (Node.Key.Value == TEXT("CustomB") || Node.Key.Value == TEXT("ReadB"))
			   {
				   Node.OriginalPosition.Y -= 1200.0;
			   }
		   }
		   ExpectSamePositions(TEXT("swapped"), Swapped);
	   });
}
} // namespace GraphFormatter::K2Layout::StyleContractTests

#endif
