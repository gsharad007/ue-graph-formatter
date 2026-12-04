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
#include "K2/K2ExecutionSpine.h"
#include "K2/K2LayoutCore.h"
#include "K2/K2RerouteRouter.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_ExecutionSequence.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_Knot.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_SwitchInteger.h"
#include "K2Node_Tunnel.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetStringLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Algo/Reverse.h"
#include "Misc/ScopeExit.h"
#include "ScopedTransaction.h"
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

	FK2FormatResult Format(const TSet<UEdGraphNode*>& Scope, const bool bRouteWires, const bool bTidy = false) const
	{
		const TStrongObjectPtr<UFormatterSettings> Settings(MakeSettings());
		if (bTidy)
		{
			// As the scorecard does: the project .graphformatter pins Canonical Reflow.
			Settings->bUseProjectFormattingStyle = false;
			Settings->K2LayoutMode = EGraphFormatterK2LayoutMode::PreserveHumanLayout;
		}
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

// Document never reads authored positions, including an authored reroute's: the knot is placed with
// the layout, not left in the channel where it was drawn.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractAuthoredRerouteTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.DocumentIndependence.AuthoredRerouteFollowsLayout",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractAuthoredRerouteTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const auto FormatWithKnotAt = [this](const FVector2D KnotPosition, TMap<FString, FIntPoint>& OutRelative)
	{
		FFixture Fixture;
		const TArray<UEdGraphNode*> Chain = Fixture.BuildChain();
		// Chain[2] is the input of the first print (Chain[1]); send it through an authored reroute.
		UEdGraphPin* Value = Chain[2]->FindPin(UEdGraphSchema_K2::PN_ReturnValue, EGPD_Output);
		UEdGraphPin* Reader = Chain[1]->FindPin(TEXT("InString"), EGPD_Input);
		FGraphNodeCreator<UK2Node_Knot> Creator(*Fixture.Graph);
		UK2Node_Knot* Knot = Creator.CreateNode(false);
		Creator.Finalize();
		Fixture.Place(Knot, KnotPosition);
		Value->BreakAllPinLinks();
		const UEdGraphSchema* Schema = Fixture.Graph->GetSchema();
		const bool bLinked = Schema->TryCreateConnection(Value, Knot->GetInputPin())
						  && Schema->TryCreateConnection(Knot->GetOutputPin(), Reader);
		if (!TestTrue(TEXT("the reroute is wired between the input and its reader"), bLinked)) { return false; }
		const FK2FormatResult Result = Fixture.Format(Fixture.All(), false);
		Describe(*this, TEXT("format"), Result);
		TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
		const FIntPoint Origin(Chain[0]->NodePosX, Chain[0]->NodePosY);
		for (const TObjectPtr<UEdGraphNode>& Pointer : Fixture.Graph->Nodes)
		{
			if (const UEdGraphNode* Node = Pointer.Get())
			{
				OutRelative.Add(Node->GetName(), FIntPoint(Node->NodePosX, Node->NodePosY) - Origin);
			}
		}
		const int32 Distance = FMath::Abs(Knot->NodePosY - Chain[1]->NodePosY);
		TestTrue(
			*FString::Printf(TEXT("the reroute is placed near its reader (%d units apart vertically)"), Distance),
			Distance <= 4 * static_cast<int32>(Cell)
		);
		return true;
	};
	TMap<FString, FIntPoint> Far;
	TMap<FString, FIntPoint> Elsewhere;
	if (!FormatWithKnotAt(FVector2D(5000.0, 5000.0), Far) || !FormatWithKnotAt(FVector2D(-3000.0, 200.0), Elsewhere))
	{
		return false;
	}
	int32 Different = 0;
	for (const TPair<FString, FIntPoint>& Node : Far)
	{
		const FIntPoint* Other = Elsewhere.Find(Node.Key);
		if (Other == nullptr || *Other != Node.Value)
		{
			++Different;
			AddInfo(FString::Printf(TEXT("%s differs"), *Node.Key));
		}
	}
	TestEqual(TEXT("moving only the authored reroute changes no formatted position"), Different, 0);
	return true;
}

// R6 owner convention: a pure input on a node's Target pin sits above that node. Its wire crosses
// the execution wire into the same node by construction, so the gate must keep the primary layout.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractTargetInputAboveTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.TargetInputAboveReader",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractTargetInputAboveTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
	UK2Node_CallFunction* Hide =
		Fixture.AddCall(AActor::StaticClass(), TEXT("SetActorHiddenInGame"), FVector2D(400.0, 0.0));
	UK2Node_CallFunction* Pawn =
		Fixture.AddCall(UGameplayStatics::StaticClass(), TEXT("GetPlayerPawn"), FVector2D(400.0, 400.0));
	UK2Node_CallFunction* Print =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(900.0, 0.0));
	const bool bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Hide, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Hide, UEdGraphSchema_K2::PN_Then, *Print, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Pawn, UEdGraphSchema_K2::PN_ReturnValue, *Hide, UEdGraphSchema_K2::PN_Self);
	if (!TestTrue(TEXT("the getter feeds the call's Target pin"), bLinked)) { return false; }
	TestTrue(TEXT("the getter is pure"), Pawn->IsNodePure());

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), true);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	for (const FString& Diagnostic : Result.Diagnostics)
	{
		TestFalse(
			*FString::Printf(TEXT("the primary layout is kept: %s"), *Diagnostic),
			Diagnostic.StartsWith(TEXT("Primary layout was unsafe because"))
		);
	}
	const FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Fixture.Graph);
	const FGraphNodeGeometrySnapshot* PawnGeometry = Geometry.FindNode(Pawn);
	if (!TestTrue(TEXT("the getter is measured"), PawnGeometry != nullptr && PawnGeometry->HasBounds()))
	{
		return false;
	}
	const double PawnHeight = PawnGeometry->Bounds->Bottom - PawnGeometry->Bounds->Top;
	TestTrue(
		*FString::Printf(
			TEXT("the getter (y %d, height %.0f) sits above the call (y %d)"), Pawn->NodePosY, PawnHeight, Hide->NodePosY
		),
		Pawn->NodePosY + PawnHeight <= Hide->NodePosY
	);
	TestEqual(TEXT("the getter is left-aligned with the call"), Pawn->NodePosX, Hide->NodePosX);
	const FGraphPinGeometrySnapshot* StartThen = Geometry.FindPin(Start->FindPin(UEdGraphSchema_K2::PN_Then));
	const FGraphPinGeometrySnapshot* HideExecute = Geometry.FindPin(Hide->FindPin(UEdGraphSchema_K2::PN_Execute));
	const FGraphPinGeometrySnapshot* HideThen = Geometry.FindPin(Hide->FindPin(UEdGraphSchema_K2::PN_Then));
	const FGraphPinGeometrySnapshot* PrintExecute = Geometry.FindPin(Print->FindPin(UEdGraphSchema_K2::PN_Execute));
	if (TestTrue(
			TEXT("the execution pins are measured"),
			StartThen != nullptr && HideExecute != nullptr && HideThen != nullptr && PrintExecute != nullptr
		))
	{
		// R1: the Target input goes above without moving the reader off the straight line.
		TestEqual(TEXT("the wire into the Target reader is straight"), HideExecute->Anchor.Y, StartThen->Anchor.Y);
		TestEqual(TEXT("the wire out of the Target reader is straight"), PrintExecute->Anchor.Y, HideThen->Anchor.Y);
	}

	const FGraphState First = Capture(*Fixture.Graph);
	const FK2FormatResult Second = Fixture.Format(Fixture.All(), true);
	Describe(*this, TEXT("second press"), Second);
	FGraphState After = Capture(*Fixture.Graph);
	After.bDirty = First.bDirty;
	ExpectSameState(*this, TEXT("second press"), First, After);
	return true;
}

// Owner, 2026-11-29: the straight line follows the flow that continues. An arm that only exits early,
// or skips the extra steps of the other arm before a merge, leaves the line, above the line when its
// pin is above the spine pin and below when below. Pin order breaks ties.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(
	FK2ContractSpineFollowsContinuationTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.SpineFollowsContinuation",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

void FK2ContractSpineFollowsContinuationTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const TCHAR* Case : { TEXT("EarlyExitAbove"),
							   TEXT("EarlyExitBelow"),
							   TEXT("SharedExit"),
							   TEXT("ExtraStepsOnTrue"),
							   TEXT("ExtraStepsOnFalse"),
							   TEXT("EqualArms") })
	{
		OutBeautifiedNames.Add(Case);
		OutTestCommands.Add(Case);
	}
}

bool FK2ContractSpineFollowsContinuationTest::RunTest(const FString& Parameters)
{
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
	FGraphNodeCreator<UK2Node_IfThenElse> BranchCreator(*Fixture.Graph);
	UK2Node_IfThenElse* Branch = BranchCreator.CreateNode(false);
	BranchCreator.Finalize();
	Fixture.Place(Branch, FVector2D(300.0, 0.0));
	const auto Print = [&Fixture](const double X, const double Y)
	{ return Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(X, Y)); };
	bool bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Branch, UEdGraphSchema_K2::PN_Execute);
	UEdGraphNode* Expected = nullptr;
	FName ExpectedPin;
	// The arm off the line and the side it belongs on: -1 above, +1 below.
	UEdGraphNode* Side = nullptr;
	int32 SideSign = 0;
	if (Parameters == TEXT("EarlyExitAbove") || Parameters == TEXT("EarlyExitBelow"))
	{
		// One output does one thing and ends; the other carries on for three nodes.
		const bool bExitOnTrue = Parameters == TEXT("EarlyExitAbove");
		const FName ExitPin = bExitOnTrue ? UEdGraphSchema_K2::PN_Then : UEdGraphSchema_K2::PN_Else;
		const FName ContinuePin = bExitOnTrue ? UEdGraphSchema_K2::PN_Else : UEdGraphSchema_K2::PN_Then;
		UK2Node_CallFunction* Exit = Print(700.0, 0.0);
		UK2Node_CallFunction* A = Print(700.0, 600.0);
		UK2Node_CallFunction* B = Print(1200.0, 600.0);
		UK2Node_CallFunction* C = Print(1700.0, 600.0);
		bLinked &= Fixture.Connect(*Branch, ExitPin, *Exit, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*Branch, ContinuePin, *A, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*A, UEdGraphSchema_K2::PN_Then, *B, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*B, UEdGraphSchema_K2::PN_Then, *C, UEdGraphSchema_K2::PN_Execute);
		Expected = A;
		ExpectedPin = ContinuePin;
		Side = Exit;
		SideSign = bExitOnTrue ? -1 : 1;
	}
	else if (Parameters == TEXT("SharedExit"))
	{
		// BPC_ResourceCarrier.CanSocketHeldItemInTarget: the early exit and the long flow end at one
		// shared node. Ending together is not a merge, so the long flow stays straight.
		UK2Node_CallFunction* End = Print(1700.0, 0.0);
		UK2Node_CallFunction* A = Print(700.0, 600.0);
		UK2Node_CallFunction* B = Print(1200.0, 600.0);
		bLinked &= Fixture.Connect(*Branch, UEdGraphSchema_K2::PN_Then, *End, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*Branch, UEdGraphSchema_K2::PN_Else, *A, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*A, UEdGraphSchema_K2::PN_Then, *B, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*B, UEdGraphSchema_K2::PN_Then, *End, UEdGraphSchema_K2::PN_Execute);
		Expected = A;
		ExpectedPin = UEdGraphSchema_K2::PN_Else;
	}
	else if (Parameters == TEXT("ExtraStepsOnTrue") || Parameters == TEXT("ExtraStepsOnFalse"))
	{
		// One arm does extra work, then both arms merge and continue. The extra steps stay straight.
		const bool bExtraOnTrue = Parameters == TEXT("ExtraStepsOnTrue");
		const FName ExtraPin = bExtraOnTrue ? UEdGraphSchema_K2::PN_Then : UEdGraphSchema_K2::PN_Else;
		const FName DirectPin = bExtraOnTrue ? UEdGraphSchema_K2::PN_Else : UEdGraphSchema_K2::PN_Then;
		UK2Node_CallFunction* Extra = Print(700.0, 600.0);
		UK2Node_CallFunction* Merge = Print(1200.0, 0.0);
		UK2Node_CallFunction* Tail = Print(1700.0, 0.0);
		bLinked &= Fixture.Connect(*Branch, ExtraPin, *Extra, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*Extra, UEdGraphSchema_K2::PN_Then, *Merge, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*Branch, DirectPin, *Merge, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*Merge, UEdGraphSchema_K2::PN_Then, *Tail, UEdGraphSchema_K2::PN_Execute);
		Expected = Extra;
		ExpectedPin = ExtraPin;
	}
	else
	{
		UK2Node_CallFunction* OnTrue = Print(700.0, 600.0);
		UK2Node_CallFunction* OnFalse = Print(700.0, 0.0);
		bLinked &= Fixture.Connect(*Branch, UEdGraphSchema_K2::PN_Then, *OnTrue, UEdGraphSchema_K2::PN_Execute)
				&& Fixture.Connect(*Branch, UEdGraphSchema_K2::PN_Else, *OnFalse, UEdGraphSchema_K2::PN_Execute);
		Expected = OnTrue;
		ExpectedPin = UEdGraphSchema_K2::PN_Then;
	}
	if (!TestTrue(TEXT("the fixture is wired"), bLinked)) { return false; }
	const UEdGraphPin* Spine = FindSpineExecutionOutput(*Branch);
	TestTrue(
		*FString::Printf(TEXT("the spine output is %s"), *ExpectedPin.ToString()),
		Spine != nullptr && Spine->PinName == ExpectedPin
	);

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	const FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Fixture.Graph);
	const FGraphPinGeometrySnapshot* Out = Geometry.FindPin(Branch->FindPin(ExpectedPin));
	const FGraphPinGeometrySnapshot* In = Geometry.FindPin(Expected->FindPin(UEdGraphSchema_K2::PN_Execute));
	const FGraphPinGeometrySnapshot* Entry = Geometry.FindPin(Branch->FindPin(UEdGraphSchema_K2::PN_Execute));
	if (TestTrue(TEXT("the pins are measured"), Out != nullptr && In != nullptr && Entry != nullptr))
	{
		TestEqual(TEXT("the continuing arm leaves the Branch straight"), In->Anchor.Y, Out->Anchor.Y);
		TestTrue(TEXT("the continuing arm is to the right of the Branch"), In->Anchor.X > Out->Anchor.X);
		if (const FGraphPinGeometrySnapshot* StartThen = Geometry.FindPin(Start->FindPin(UEdGraphSchema_K2::PN_Then)))
		{
			TestEqual(TEXT("the wire into the Branch is straight"), Entry->Anchor.Y, StartThen->Anchor.Y);
		}
	}
	if (Side != nullptr && Out != nullptr)
	{
		const FGraphNodeGeometrySnapshot* SideGeometry = Geometry.FindNode(Side);
		const FGraphNodeGeometrySnapshot* BranchGeometry = Geometry.FindNode(Branch);
		if (TestTrue(
				TEXT("the side arm is measured"),
				SideGeometry != nullptr && SideGeometry->HasBounds() && BranchGeometry != nullptr
					&& BranchGeometry->HasBounds()
			))
		{
			const bool bAbove = SideGeometry->Bounds->Bottom <= BranchGeometry->Bounds->Top;
			const bool bBelow = SideGeometry->Bounds->Top >= BranchGeometry->Bounds->Bottom;
			TestTrue(
				*FString::Printf(
					TEXT("the side arm (y %.0f..%.0f) is %s the Branch (y %.0f..%.0f)"),
					SideGeometry->Bounds->Top,
					SideGeometry->Bounds->Bottom,
					SideSign < 0 ? TEXT("above") : TEXT("below"),
					BranchGeometry->Bounds->Top,
					BranchGeometry->Bounds->Bottom
				),
				SideSign < 0 ? bAbove : bBelow
			);
		}
	}
	return true;
}

// Owner reroute rules for an authored data chain in Document: one straight lane on a grid row, at
// least one cell clear of the nodes it spans, below them, the last knot in the reader's input column.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractAuthoredLaneTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.AuthoredRerouteLane",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractAuthoredLaneTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
	UK2Node_CallFunction* Trace =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("LineTraceSingle"), FVector2D(300.0, 0.0));
	UK2Node_CallFunction* First =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(800.0, 0.0));
	UK2Node_CallFunction* Reader =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(1300.0, 0.0));
	TArray<UK2Node_Knot*> Knots;
	for (const FVector2D Position : { FVector2D(700.0, -500.0), FVector2D(1100.0, 900.0) })
	{
		FGraphNodeCreator<UK2Node_Knot> Creator(*Fixture.Graph);
		UK2Node_Knot* Knot = Creator.CreateNode(false);
		Creator.Finalize();
		Knots.Add(Fixture.Place(Knot, Position));
	}
	const UEdGraphSchema* Schema = Fixture.Graph->GetSchema();
	const bool bLinked =
		Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Trace, UEdGraphSchema_K2::PN_Execute)
		&& Fixture.Connect(*Trace, UEdGraphSchema_K2::PN_Then, *First, UEdGraphSchema_K2::PN_Execute)
		&& Fixture.Connect(*First, UEdGraphSchema_K2::PN_Then, *Reader, UEdGraphSchema_K2::PN_Execute)
		&& Schema->TryCreateConnection(
			Trace->FindPin(UEdGraphSchema_K2::PN_ReturnValue, EGPD_Output), Knots[0]->GetInputPin()
		)
		&& Schema->TryCreateConnection(Knots[0]->GetOutputPin(), Knots[1]->GetInputPin())
		&& Schema->TryCreateConnection(Knots[1]->GetOutputPin(), Reader->FindPin(TEXT("bPrintToScreen"), EGPD_Input));
	if (!TestTrue(TEXT("the trace result reaches the second print through two reroutes"), bLinked)) { return false; }
	const FGraphState Before = Capture(*Fixture.Graph);

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	for (const FString& Diagnostic : Result.Diagnostics)
	{
		TestFalse(
			*FString::Printf(TEXT("the primary layout is kept: %s"), *Diagnostic),
			Diagnostic.StartsWith(TEXT("Primary layout was unsafe because"))
		);
	}
	const FGraphState After = Capture(*Fixture.Graph);
	TestTrue(
		TEXT("links are exactly the same"), After.Links.Num() == Before.Links.Num() && After.Links.Includes(Before.Links)
	);
	TestEqual(TEXT("no reroute added or removed"), After.KnotCount, Before.KnotCount);

	const FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Fixture.Graph);
	const auto Box = [&Geometry](const UEdGraphNode* Node)
	{
		const FGraphNodeGeometrySnapshot* Snapshot = Geometry.FindNode(Node);
		const FVector2D Size = Snapshot != nullptr && Snapshot->HasBounds() ? Snapshot->Bounds->GetSize()
																			: FVector2D::ZeroVector;
		return FBox2D(FVector2D(Node->NodePosX, Node->NodePosY), FVector2D(Node->NodePosX, Node->NodePosY) + Size);
	};
	const FVector2D FirstCentre(Knots[0]->NodePosX + 21.0, Knots[0]->NodePosY + 12.0);
	const FVector2D LastCentre(Knots[1]->NodePosX + 21.0, Knots[1]->NodePosY + 12.0);
	AddInfo(
		FString::Printf(
			TEXT("knots at (%.0f, %.0f) and (%.0f, %.0f)"), FirstCentre.X, FirstCentre.Y, LastCentre.X, LastCentre.Y
		)
	);
	TestEqual(TEXT("the lane is straight"), FirstCentre.Y, LastCentre.Y);
	TestTrue(TEXT("knot centres sit on a grid row"), FMath::IsNearlyZero(FMath::Fmod(LastCentre.Y, Cell)));
	for (const UEdGraphNode* Node : TArray<const UEdGraphNode*>{ Start, Trace, First, Reader })
	{
		const FBox2D Bounds = Box(Node);
		if (Bounds.Max.X < FirstCentre.X - 21.0 || Bounds.Min.X > LastCentre.X + 21.0) { continue; }
		TestTrue(
			*FString::Printf(TEXT("the lane is a cell below %s (bottom %.0f)"), *Node->GetName(), Bounds.Max.Y),
			LastCentre.Y >= Bounds.Max.Y + Cell
		);
	}
	TestTrue(
		*FString::Printf(TEXT("the last knot is in the reader's input column (reader x %d)"), Reader->NodePosX),
		FMath::Abs(LastCentre.X - (Reader->NodePosX + 10.0)) <= 32.0
	);
	TestTrue(TEXT("the first knot is right of the trace"), FirstCentre.X - 21.0 >= Box(Trace).Max.X - 1.0);

	const FK2FormatResult Second = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("second press"), Second);
	FGraphState Again = Capture(*Fixture.Graph);
	Again.bDirty = After.bDirty;
	ExpectSameState(*this, TEXT("second press"), After, Again);
	return true;
}

// Owner reroute rules for a generated route in Document: a data wire that would pass under the node
// between its ends gets a lane on a grid row, a cell below what it spans, its first knot on the next
// node's input edge and its last in the reader's input column; press two changes nothing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractGeneratedLaneTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.GeneratedRerouteLane",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractGeneratedLaneTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
	UK2Node_CallFunction* Trace =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("LineTraceSingle"), FVector2D(300.0, 0.0));
	UK2Node_CallFunction* Between =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(800.0, 0.0));
	UK2Node_CallFunction* Reader =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(1300.0, 0.0));
	const bool bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Trace, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Trace, UEdGraphSchema_K2::PN_Then, *Between, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Between, UEdGraphSchema_K2::PN_Then, *Reader, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Trace, UEdGraphSchema_K2::PN_ReturnValue, *Reader, TEXT("bPrintToScreen"));
	if (!TestTrue(TEXT("the trace result feeds the second print directly"), bLinked)) { return false; }

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), true);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	TArray<const UK2Node_Knot*> Knots;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Fixture.Graph->Nodes)
	{
		if (const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Pointer.Get())) { Knots.Add(Knot); }
	}
	if (!TestTrue(TEXT("the wire is rerouted"), Knots.Num() >= 2)) { return false; }
	Knots.Sort([](const UK2Node_Knot& A, const UK2Node_Knot& B) { return A.NodePosX < B.NodePosX; });
	const UEdGraphPin* ReaderPin = Reader->FindPin(TEXT("bPrintToScreen"), EGPD_Input);
	const UEdGraphPin* Feed = ReaderPin->LinkedTo.Num() == 1 ? ReaderPin->LinkedTo[0] : nullptr;
	TestTrue(TEXT("the reader is fed by the last reroute"), Feed != nullptr && Feed->GetOwningNode() == Knots.Last());

	const FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Fixture.Graph);
	const auto Box = [&Geometry](const UEdGraphNode* Node)
	{
		const FGraphNodeGeometrySnapshot* Snapshot = Geometry.FindNode(Node);
		const FVector2D Size = Snapshot != nullptr && Snapshot->HasBounds() ? Snapshot->Bounds->GetSize()
																			: FVector2D::ZeroVector;
		return FBox2D(FVector2D(Node->NodePosX, Node->NodePosY), FVector2D(Node->NodePosX, Node->NodePosY) + Size);
	};
	const auto Centre = [](const UK2Node_Knot* Knot) { return FVector2D(Knot->NodePosX + 21.0, Knot->NodePosY + 12.0); };
	for (const UK2Node_Knot* Knot : Knots)
	{
		AddInfo(FString::Printf(TEXT("knot at (%.0f, %.0f)"), Centre(Knot).X, Centre(Knot).Y));
		TestEqual(TEXT("the lane is straight"), Centre(Knot).Y, Centre(Knots[0]).Y);
	}
	const double LaneY = Centre(Knots[0]).Y;
	TestTrue(TEXT("knot centres sit on a grid row"), FMath::IsNearlyZero(FMath::Fmod(LaneY, Cell)));
	for (const UEdGraphNode* Node : TArray<const UEdGraphNode*>{ Start, Trace, Between, Reader })
	{
		const FBox2D Bounds = Box(Node);
		if (Bounds.Max.X < Centre(Knots[0]).X - 21.0 || Bounds.Min.X > Centre(Knots.Last()).X + 21.0) { continue; }
		TestTrue(
			*FString::Printf(TEXT("the lane is a cell below %s (bottom %.0f)"), *Node->GetName(), Bounds.Max.Y),
			LaneY >= Bounds.Max.Y + Cell
		);
	}
	TestTrue(
		*FString::Printf(TEXT("the first knot is on the next node's input edge (x %d)"), Between->NodePosX),
		FMath::Abs(Centre(Knots[0]).X - Between->NodePosX) <= 16.0
	);
	TestTrue(
		*FString::Printf(TEXT("the last knot is in the reader's input column (reader x %d)"), Reader->NodePosX),
		FMath::Abs(Centre(Knots.Last()).X - (Reader->NodePosX + 10.0)) <= 32.0
	);

	const FGraphState After = Capture(*Fixture.Graph);
	const FK2FormatResult Second = Fixture.Format(Fixture.All(), true);
	Describe(*this, TEXT("second press"), Second);
	FGraphState Again = Capture(*Fixture.Graph);
	Again.bDirty = After.bDirty;
	ExpectSameState(*this, TEXT("second press"), After, Again);
	return true;
}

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

// H3: inside a caller's transaction a routing failure could not be rolled back alone, so a routed
// format refuses before editing; a node-only format cannot fail fatally and still runs.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractNestedTransactionTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.Atomic.NestedRoutedFormatRefusesBeforeEditing",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractNestedTransactionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	if (GEditor == nullptr || GEditor->IsTransactionActive())
	{
		AddError(TEXT("An idle editor transaction buffer is required."));
		return false;
	}
	FFixture Fixture;
	Fixture.BuildChain();
	Fixture.Graph->GetOutermost()->SetDirtyFlag(false);
	const FGraphState Before = Capture(*Fixture.Graph);
	const int32 QueueBefore = UndoQueueLength();
	{
		const FScopedTransaction Outer(FText::FromString(TEXT("GraphFormatter nested caller")));
		const FK2FormatResult Routed = Fixture.Format(Fixture.All(), true);
		Describe(*this, TEXT("nested routed"), Routed);
		TestTrue(TEXT("the nested routed format is refused"), Routed.Status == EK2FormatStatus::LayoutFailed);
		ExpectSameState(*this, TEXT("after the refused nested format"), Before, Capture(*Fixture.Graph));

		const FK2FormatResult NodesOnly = Fixture.Format(Fixture.All(), false);
		Describe(*this, TEXT("nested node-only"), NodesOnly);
		TestTrue(TEXT("a nested node-only format still runs"), NodesOnly.Status == EK2FormatStatus::Formatted);
	}
	TestEqual(TEXT("the caller's transaction is the only new Undo entry"), UndoQueueLength(), QueueBefore + 1);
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
	if (Parameters == TEXT("CommentCannotExcludeNode"))
	{
		const auto WithPrefix = [](const FK2FormatResult& Result, const TCHAR* Prefix)
		{
			TArray<FString> Matches = Result.Diagnostics.FilterByPredicate([Prefix](const FString& Diagnostic)
																		   { return Diagnostic.StartsWith(Prefix); });
			Matches.Sort();
			return Matches;
		};
		// Owner, 2026-11-29: membership is the graph as it is; a node inside the rectangle is a member.
		// Press one already plans with the membership press two reads, and reports the growth instead.
		TestFalse(TEXT("press one reports the comment growth"), WithPrefix(First, TEXT("Comment growth: ")).IsEmpty());
		TestTrue(TEXT("press one reports no C1"), WithPrefix(First, TEXT("C1: ")).IsEmpty());
		TestTrue(TEXT("press two reports no C1"), WithPrefix(Second, TEXT("C1: ")).IsEmpty());
		TestTrue(TEXT("press two reports no growth"), WithPrefix(Second, TEXT("Comment growth: ")).IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractCommentSplitTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.CommentSplitsAcrossSlices",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractCommentSplitTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// The comment holds Start, Branch and the false arm; the true arm is drawn on the spine, inside
	// the rectangle of those three, so one comment would enclose it.
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
	FGraphNodeCreator<UK2Node_IfThenElse> BranchCreator(*Fixture.Graph);
	UK2Node_IfThenElse* Branch = BranchCreator.CreateNode(false);
	BranchCreator.Finalize();
	Fixture.Place(Branch, FVector2D(300.0, 0.0));
	UK2Node_CallFunction* OnFalse =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(600.0, 200.0));
	UK2Node_CallFunction* OnTrue =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(600.0, 3000.0));
	const bool bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Branch, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Branch, UEdGraphSchema_K2::PN_Then, *OnTrue, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Branch, UEdGraphSchema_K2::PN_Else, *OnFalse, UEdGraphSchema_K2::PN_Execute);
	if (!TestTrue(TEXT("the branch is wired"), bLinked)) { return false; }
	UEdGraphNode_Comment* Comment = Fixture.AddComment(FVector2D(-64.0, -64.0), FVector2D(1200.0, 600.0));
	Comment->NodeComment = TEXT("Lifetime");
	const TArray<UEdGraphNode*> Entries = { Start, OnFalse, OnTrue };
	const TCHAR* const Names[] = { TEXT("Start"), TEXT("the false arm") };

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	if (!TestTrue(
			TEXT("precondition: the true arm is on the spine and the false arm below it"),
			OnTrue->NodePosY < OnFalse->NodePosY && OnTrue->NodePosX > Branch->NodePosX
		))
	{
		return false;
	}
	TArray<const UEdGraphNode_Comment*> Comments;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Fixture.Graph->Nodes)
	{
		if (const UEdGraphNode_Comment* Found = Cast<UEdGraphNode_Comment>(Pointer.Get())) { Comments.Add(Found); }
	}
	TestEqual(TEXT("the comment became one comment per slice"), Comments.Num(), 2);
	TestEqual(TEXT("one comment was created"), Result.CreatedCommentCount, 1);
	const auto Rect = [](const UEdGraphNode& Node)
	{
		return FBox2D(
			FVector2D(Node.NodePosX, Node.NodePosY),
			FVector2D(Node.NodePosX + Node.NodeWidth, Node.NodePosY + Node.NodeHeight)
		);
	};
	const auto NodeRect = [](const UEdGraphNode& Node)
	{ return FBox2D(FVector2D(Node.NodePosX, Node.NodePosY), FVector2D(Node.NodePosX + 1.0, Node.NodePosY + 1.0)); };
	for (const UEdGraphNode_Comment* Each : Comments)
	{
		TestEqual(TEXT("a split comment keeps the text"), Each->NodeComment, FString(TEXT("Lifetime")));
		TestFalse(TEXT("no comment covers the true arm"), Rect(*Each).Intersect(NodeRect(*OnTrue)));
	}
	for (const int32 Member : { 0, 1 })
	{
		TestTrue(
			*FString::Printf(TEXT("%s is still inside a comment"), Names[Member]),
			Comments.ContainsByPredicate([&](const UEdGraphNode_Comment* Each)
										 { return Rect(*Each).IsInside(NodeRect(*Entries[Member]).GetCenter()); })
		);
	}
	TestFalse(
		TEXT("no C1 report"),
		Result.Diagnostics.ContainsByPredicate([](const FString& Line) { return Line.StartsWith(TEXT("C1")); })
	);

	const FGraphState First = Capture(*Fixture.Graph);
	const FK2FormatResult Second = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("second press"), Second);
	const FGraphState After = Capture(*Fixture.Graph);
	TestEqual(TEXT("press two creates no comment"), Second.CreatedCommentCount, 0);
	TestTrue(TEXT("press two changes nothing"), First.Positions.OrderIndependentCompareEqual(After.Positions));
	TestTrue(TEXT("press two keeps both comments"), First.Comments.OrderIndependentCompareEqual(After.Comments));
	return true;
}

// Owner (2026-12-01): an authored reroute on an exec wire takes no column. A node reached through one
// sits in the first column after its exec source, like a node reached directly.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractExecRerouteTakesNoColumnTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.ExecRerouteTakesNoColumn",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractExecRerouteTakesNoColumnTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
	FGraphNodeCreator<UK2Node_IfThenElse> BranchCreator(*Fixture.Graph);
	UK2Node_IfThenElse* Branch = BranchCreator.CreateNode(false);
	BranchCreator.Finalize();
	Fixture.Place(Branch, FVector2D(300.0, 0.0));
	UK2Node_CallFunction* OnTrue =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(600.0, 0.0));
	UK2Node_CallFunction* After =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(1000.0, 0.0));
	UK2Node_CallFunction* OnFalse =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(1400.0, 600.0));
	FGraphNodeCreator<UK2Node_Knot> KnotCreator(*Fixture.Graph);
	UK2Node_Knot* Knot = KnotCreator.CreateNode(false);
	KnotCreator.Finalize();
	Fixture.Place(Knot, FVector2D(2000.0, 900.0));
	const UEdGraphSchema* Schema = Fixture.Graph->GetSchema();
	const bool bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Branch, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Branch, UEdGraphSchema_K2::PN_Then, *OnTrue, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*OnTrue, UEdGraphSchema_K2::PN_Then, *After, UEdGraphSchema_K2::PN_Execute)
					  && Schema->TryCreateConnection(Branch->GetElsePin(), Knot->GetInputPin())
					  && Schema->TryCreateConnection(Knot->GetOutputPin(), OnFalse->GetExecPin());
	if (!TestTrue(TEXT("the false arm runs through a reroute"), bLinked)) { return false; }

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	TestEqual(TEXT("the false arm is in the column after the branch"), OnFalse->NodePosX, OnTrue->NodePosX);
	TestTrue(TEXT("the false arm is below the spine"), OnFalse->NodePosY > OnTrue->NodePosY);
	TestTrue(
		TEXT("the reroute is between the branch and the false arm"),
		Knot->NodePosX > Branch->NodePosX && Knot->NodePosX < OnFalse->NodePosX
	);

	const FGraphState First = Capture(*Fixture.Graph);
	const FK2FormatResult Second = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("second press"), Second);
	TestTrue(
		TEXT("press two changes nothing"), First.Positions.OrderIndependentCompareEqual(Capture(*Fixture.Graph).Positions)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractMergeExecRerouteBesideSourceTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.MergeExecRerouteBesideSource",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractMergeExecRerouteBesideSourceTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
	FGraphNodeCreator<UK2Node_ExecutionSequence> SequenceCreator(*Fixture.Graph);
	UK2Node_ExecutionSequence* Sequence = SequenceCreator.CreateNode(false);
	SequenceCreator.Finalize();
	Sequence->AddInputPin();
	Sequence->AddInputPin();
	Fixture.Place(Sequence, FVector2D(300.0, 0.0));
	UK2Node_CallFunction* PrintA =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(900.0, 0.0));
	UK2Node_CallFunction* PrintB =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(900.0, 600.0));
	const auto AddKnot = [&Fixture](const FVector2D Position)
	{
		FGraphNodeCreator<UK2Node_Knot> KnotCreator(*Fixture.Graph);
		UK2Node_Knot* Knot = KnotCreator.CreateNode(false);
		KnotCreator.Finalize();
		Fixture.Place(Knot, Position);
		return Knot;
	};
	UK2Node_Knot* KnotA = AddKnot(FVector2D(600.0, 40.0));
	UK2Node_Knot* KnotB = AddKnot(FVector2D(600.0, 600.0));
	const UEdGraphSchema* Schema = Fixture.Graph->GetSchema();
	bool bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Sequence, UEdGraphSchema_K2::PN_Execute);
	for (int32 Index = 0; Index < 4; ++Index)
	{
		UEdGraphPin* Then = Sequence->GetThenPinGivenIndex(Index);
		bLinked &= Then != nullptr && Schema->TryCreateConnection(Then, (Index < 2 ? KnotA : KnotB)->GetInputPin());
	}
	bLinked &= Schema->TryCreateConnection(KnotA->GetOutputPin(), PrintA->GetExecPin())
			&& Schema->TryCreateConnection(KnotB->GetOutputPin(), PrintB->GetExecPin());
	// A wired data input keeps the prints out of the terminal staircase, so only the merge rule applies.
	for (UK2Node_CallFunction* Print : { PrintA, PrintB })
	{
		UK2Node_CallFunction* Input = Fixture.AddCall(
			UKismetStringLibrary::StaticClass(),
			TEXT("Conv_IntToString"),
			FVector2D(Print->NodePosX - 300.0, Print->NodePosY + 200.0)
		);
		bLinked &= Fixture.Connect(*Input, UEdGraphSchema_K2::PN_ReturnValue, *Print, TEXT("InString"));
	}
	if (!TestTrue(TEXT("two pairs of Sequence outputs merge through reroutes"), bLinked)) { return false; }

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	TestTrue(TEXT("Print B is below Print A"), PrintB->NodePosY > PrintA->NodePosY);
	TestTrue(
		TEXT("both reroutes are right of the Sequence and left of the prints"),
		KnotA->NodePosX > Sequence->NodePosX && KnotB->NodePosX < PrintB->NodePosX
	);
	TestTrue(TEXT("the lower reroute sits beside the Sequence, above its reader"), KnotB->NodePosY < PrintB->NodePosY);
	TestFalse(
		TEXT("the staircase leaves prints with wired inputs alone"),
		Result.Diagnostics.ContainsByPredicate([](const FString& Line) { return Line.StartsWith(TEXT("Staircase:")); })
	);

	const FGraphState First = Capture(*Fixture.Graph);
	const FK2FormatResult Second = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("second press"), Second);
	TestTrue(
		TEXT("press two changes nothing"), First.Positions.OrderIndependentCompareEqual(Capture(*Fixture.Graph).Positions)
	);
	return true;
}

// Owner (2026-12-01, "B"): when every exec output of a node ends at a terminal node (no exec output, no
// wired data input), each terminal sits on its pin's row and steps right where it would overlap.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractTerminalStaircaseTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.TerminalStaircase",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractTerminalStaircaseTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	IConsoleVariable* Staircase =
		IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Experiment.TerminalStaircase"));
	if (!TestNotNull(TEXT("the staircase switch exists"), Staircase)) { return false; }
	const int32 Previous = Staircase->GetInt();
	ON_SCOPE_EXIT { Staircase->Set(Previous, ECVF_SetByCode); };

	struct FSwitchGraph
	{
		FFixture Fixture;
		UK2Node_SwitchInteger* Switch = nullptr;
		TArray<UK2Node_CallFunction*> Prints;
		bool bLinked = false;
	};
	const auto Build = [](FSwitchGraph& Out)
	{
		FFixture& Fixture = Out.Fixture;
		UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
		FGraphNodeCreator<UK2Node_SwitchInteger> SwitchCreator(*Fixture.Graph);
		Out.Switch = SwitchCreator.CreateNode(false);
		SwitchCreator.Finalize();
		for (int32 Index = 0; Index < 3; ++Index)
		{
			Out.Switch->AddPinToSwitchNode();
		}
		Fixture.Place(Out.Switch, FVector2D(300.0, 0.0));
		Out.bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Out.Switch, UEdGraphSchema_K2::PN_Execute);
		const UEdGraphSchema* Schema = Fixture.Graph->GetSchema();
		for (UEdGraphPin* Pin : TArray<UEdGraphPin*>(Out.Switch->Pins))
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output || Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
			{
				continue;
			}
			UK2Node_CallFunction* Print = Fixture.AddCall(
				UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(900.0, 400.0 * Out.Prints.Num())
			);
			Out.bLinked &= Schema->TryCreateConnection(Pin, Print->GetExecPin());
			Out.Prints.Add(Print);
		}
	};
	const auto SortedByRow = [](TArray<UK2Node_CallFunction*> Prints)
	{
		Prints.Sort([](const UK2Node_CallFunction& A, const UK2Node_CallFunction& B) { return A.NodePosY < B.NodePosY; });
		return Prints;
	};
	const auto RowSpan = [](const TArray<UK2Node_CallFunction*>& Sorted)
	{ return Sorted.Last()->NodePosY - Sorted[0]->NodePosY; };

	Staircase->Set(1, ECVF_SetByCode);
	FSwitchGraph On;
	Build(On);
	if (!TestTrue(TEXT("four Switch outputs each end at a print"), On.bLinked && On.Prints.Num() == 4))
	{
		return false;
	}
	const FK2FormatResult Result = On.Fixture.Format(On.Fixture.All(), false);
	Describe(*this, TEXT("format"), Result);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	TestTrue(
		TEXT("the staircase reports the Switch"),
		Result.Diagnostics.ContainsByPredicate(
			[&On](const FString& Line)
			{ return Line.StartsWith(TEXT("Staircase:")) && Line.Contains(On.Switch->GetName()); }
		)
	);
	const TArray<UK2Node_CallFunction*> Sorted = SortedByRow(On.Prints);
	TestTrue(TEXT("the top print is on the Switch's first rows"), FMath::Abs(Sorted[0]->NodePosY - On.Switch->NodePosY) < Cell);
	TestTrue(TEXT("the prints sit on the Switch's pin rows"), RowSpan(Sorted) < 2.0 * Cell);
	for (int32 Index = 1; Index < Sorted.Num(); ++Index)
	{
		TestTrue(
			*FString::Printf(TEXT("print %d steps right of the print above"), Index),
			Sorted[Index]->NodePosX > Sorted[Index - 1]->NodePosX
		);
		TestTrue(
			*FString::Printf(TEXT("print %d is right of the Switch"), Index), Sorted[Index]->NodePosX > On.Switch->NodePosX
		);
	}

	const FGraphState First = Capture(*On.Fixture.Graph);
	const FK2FormatResult Second = On.Fixture.Format(On.Fixture.All(), false);
	Describe(*this, TEXT("second press"), Second);
	TestTrue(
		TEXT("press two changes nothing"), First.Positions.OrderIndependentCompareEqual(Capture(*On.Fixture.Graph).Positions)
	);

	Staircase->Set(0, ECVF_SetByCode);
	FSwitchGraph Off;
	Build(Off);
	const FK2FormatResult OffResult = Off.Fixture.Format(Off.Fixture.All(), false);
	Describe(*this, TEXT("staircase off"), OffResult);
	TestTrue(TEXT("without the staircase the prints stack in a column"), RowSpan(SortedByRow(Off.Prints)) >= 2.0 * Cell);
	return true;
}

/** A macro instance whose only pin is a string output named Label; nullptr if the macro cannot be built. */
UK2Node_MacroInstance* AddDataOnlyMacro(FFixture& Fixture, const FVector2D Position)
{
	UEdGraph* MacroGraph = FBlueprintEditorUtils::CreateNewGraph(
		Fixture.Blueprint.Get(),
		MakeUniqueObjectName(Fixture.Blueprint.Get(), UEdGraph::StaticClass(), TEXT("GetLabel")),
		UEdGraph::StaticClass(),
		UEdGraphSchema_K2::StaticClass()
	);
	FBlueprintEditorUtils::AddMacroGraph(Fixture.Blueprint.Get(), MacroGraph, true, nullptr);
	UK2Node_Tunnel* Exit = nullptr;
	for (UEdGraphNode* Node : MacroGraph->Nodes)
	{
		UK2Node_Tunnel* Tunnel = Cast<UK2Node_Tunnel>(Node);
		if (Tunnel != nullptr && Tunnel->bCanHaveInputs) { Exit = Tunnel; }
	}
	if (Exit == nullptr) { return nullptr; }
	FEdGraphPinType StringType;
	StringType.PinCategory = UEdGraphSchema_K2::PC_String;
	Exit->CreateUserDefinedPin(TEXT("Label"), StringType, EGPD_Input);
	FGraphNodeCreator<UK2Node_MacroInstance> MacroCreator(*Fixture.Graph);
	UK2Node_MacroInstance* Macro = MacroCreator.CreateNode(false);
	Macro->SetMacroGraph(MacroGraph);
	MacroCreator.Finalize();
	bool bExecless = Macro->FindPin(TEXT("Label"), EGPD_Output) != nullptr;
	for (const UEdGraphPin* Pin : Macro->Pins)
	{
		bExecless &= Pin != nullptr && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec;
	}
	return bExecless ? Fixture.Place(Macro, Position) : nullptr;
}

// Owner (2026-12-01): a node with no exec wire whose values are read (for example a macro with only data
// pins, which Unreal does not report as pure) is an input of its reader, not a section of its own.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractExeclessMacroIsInputTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.ExeclessMacroIsInput",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractExeclessMacroIsInputTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(0.0, 0.0));
	UK2Node_CallFunction* PrintA =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(400.0, 0.0));
	UK2Node_CallFunction* PrintB =
		Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(800.0, 0.0));
	UK2Node_MacroInstance* Macro = AddDataOnlyMacro(Fixture, FVector2D(2400.0, 1600.0));
	if (!TestNotNull(TEXT("the macro has one data output and no exec pins"), Macro)) { return false; }
	const bool bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *PrintA, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*PrintA, UEdGraphSchema_K2::PN_Then, *PrintB, UEdGraphSchema_K2::PN_Execute)
					  && Fixture.Connect(*Macro, TEXT("Label"), *PrintB, TEXT("InString"));
	if (!TestTrue(TEXT("the macro feeds the second print"), bLinked)) { return false; }

	const FK2FormatResult Result = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("format"), Result);
	AddInfo(
		FString::Printf(
			TEXT("PrintA (%d,%d) PrintB (%d,%d) Macro (%d,%d)"),
			PrintA->NodePosX,
			PrintA->NodePosY,
			PrintB->NodePosX,
			PrintB->NodePosY,
			Macro->NodePosX,
			Macro->NodePosY
		)
	);
	TestTrue(TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted);
	TestTrue(TEXT("the macro is right of the print before its reader"), Macro->NodePosX > PrintA->NodePosX);
	TestTrue(TEXT("the macro is not right of its reader"), Macro->NodePosX <= PrintB->NodePosX);
	TestTrue(TEXT("the macro stacks under its reader"), Macro->NodePosY > PrintB->NodePosY);
	TestTrue(TEXT("the macro stays near its reader"), Macro->NodePosY - PrintB->NodePosY < 3.0 * Cell);

	const FGraphState First = Capture(*Fixture.Graph);
	const FK2FormatResult Second = Fixture.Format(Fixture.All(), false);
	Describe(*this, TEXT("second press"), Second);
	TestTrue(
		TEXT("press two changes nothing"), First.Positions.OrderIndependentCompareEqual(Capture(*Fixture.Graph).Positions)
	);
	return true;
}

// Partial selections (FORMATTING_STYLES.md): unselected nodes stay where they are, in both styles, also
// when an exec reroute, a staircase terminal or an exec-less input sits outside the selection.
IMPLEMENT_COMPLEX_AUTOMATION_TEST(
	FK2ContractPartialSelectionTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.OwnerConventions.PartialSelection",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

void FK2ContractPartialSelectionTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const TCHAR* Style : { TEXT("Document"), TEXT("Tidy") })
	{
		for (const TCHAR* Case : { TEXT("SwitchOnly"),
								   TEXT("OneTerminalOut"),
								   TEXT("RerouteOut"),
								   TEXT("ReaderOut"),
								   TEXT("MacroOnly"),
								   TEXT("MacroOut") })
		{
			const FString Name = FString::Printf(TEXT("%s.%s"), Style, Case);
			OutBeautifiedNames.Add(Name);
			OutTestCommands.Add(Name);
		}
	}
}

bool FK2ContractPartialSelectionTest::RunTest(const FString& Parameters)
{
	FString Style;
	FString Case;
	if (!Parameters.Split(TEXT("."), &Style, &Case))
	{
		AddError(FString::Printf(TEXT("Unknown case '%s'."), *Parameters));
		return false;
	}
	const bool bTidy = Style == TEXT("Tidy");
	FFixture Fixture;
	UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(-200.0, 300.0));
	TSet<UEdGraphNode*> Unselected;
	bool bLinked = true;
	if (Case.StartsWith(TEXT("Macro")))
	{
		UK2Node_CallFunction* PrintA =
			Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(500.0, -100.0));
		UK2Node_CallFunction* PrintB =
			Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(1100.0, 400.0));
		UK2Node_MacroInstance* Macro = AddDataOnlyMacro(Fixture, FVector2D(2400.0, 1600.0));
		if (!TestNotNull(TEXT("the macro has one data output and no exec pins"), Macro)) { return false; }
		bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *PrintA, UEdGraphSchema_K2::PN_Execute)
			   && Fixture.Connect(*PrintA, UEdGraphSchema_K2::PN_Then, *PrintB, UEdGraphSchema_K2::PN_Execute)
			   && Fixture.Connect(*Macro, TEXT("Label"), *PrintB, TEXT("InString"));
		if (Case == TEXT("MacroOnly")) { Unselected = { Start, PrintA, PrintB }; }
		else
		{
			Unselected = { Macro };
		}
	}
	else
	{
		FGraphNodeCreator<UK2Node_SwitchInteger> SwitchCreator(*Fixture.Graph);
		UK2Node_SwitchInteger* Switch = SwitchCreator.CreateNode(false);
		SwitchCreator.Finalize();
		for (int32 Index = 0; Index < 3; ++Index)
		{
			Switch->AddPinToSwitchNode();
		}
		Fixture.Place(Switch, FVector2D(300.0, 100.0));
		FGraphNodeCreator<UK2Node_Knot> KnotCreator(*Fixture.Graph);
		UK2Node_Knot* Knot = KnotCreator.CreateNode(false);
		KnotCreator.Finalize();
		Fixture.Place(Knot, FVector2D(700.0, 900.0));
		bLinked = Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Switch, UEdGraphSchema_K2::PN_Execute);
		const UEdGraphSchema* Schema = Fixture.Graph->GetSchema();
		TArray<UK2Node_CallFunction*> Prints;
		for (UEdGraphPin* Pin : TArray<UEdGraphPin*>(Switch->Pins))
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output || Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
			{
				continue;
			}
			UK2Node_CallFunction* Print = Fixture.AddCall(
				UKismetSystemLibrary::StaticClass(),
				TEXT("PrintString"),
				FVector2D(1000.0 + 150.0 * Prints.Num(), 450.0 * Prints.Num())
			);
			if (Prints.Num() == 1)
			{
				bLinked &= Schema->TryCreateConnection(Pin, Knot->GetInputPin())
						&& Schema->TryCreateConnection(Knot->GetOutputPin(), Print->GetExecPin());
			}
			else
			{
				bLinked &= Schema->TryCreateConnection(Pin, Print->GetExecPin());
			}
			Prints.Add(Print);
		}
		bLinked &= Prints.Num() == 4;
		if (Case == TEXT("SwitchOnly")) { Unselected = { Prints[0], Prints[1], Prints[2], Prints[3], Knot }; }
		else if (Case == TEXT("OneTerminalOut")) { Unselected = { Prints[2] }; }
		else if (Case == TEXT("RerouteOut")) { Unselected = { Knot }; }
		else if (Case == TEXT("ReaderOut")) { Unselected = { Prints[1] }; }
		else
		{
			AddError(FString::Printf(TEXT("Unknown case '%s'."), *Parameters));
			return false;
		}
	}
	if (!TestTrue(TEXT("the fixture is wired"), bLinked)) { return false; }

	TSet<UEdGraphNode*> Scope = Fixture.All();
	for (UEdGraphNode* Node : Unselected)
	{
		Scope.Remove(Node);
	}
	const FGraphState Before = Capture(*Fixture.Graph);
	const FK2FormatResult Result = Fixture.Format(Scope, false, bTidy);
	Describe(*this, TEXT("press one"), Result);
	TestTrue(
		TEXT("the format does not fail"),
		Result.Status == EK2FormatStatus::Formatted || Result.Status == EK2FormatStatus::NoChanges
	);
	const FGraphState First = Capture(*Fixture.Graph);
	for (const UEdGraphNode* Node : Unselected)
	{
		const FIntPoint Was = Before.Positions.FindRef(Node->GetName());
		const FIntPoint Now = First.Positions.FindRef(Node->GetName());
		TestTrue(
			*FString::Printf(TEXT("unselected %s stays (was %d,%d, now %d,%d)"), *Node->GetName(), Was.X, Was.Y, Now.X, Now.Y),
			Was == Now
		);
	}
	TestTrue(TEXT("links are unchanged"), First.Links.Num() == Before.Links.Num() && First.Links.Includes(Before.Links));

	const FK2FormatResult Second = Fixture.Format(Scope, false, bTidy);
	Describe(*this, TEXT("press two"), Second);
	TestTrue(
		TEXT("press two changes nothing"), First.Positions.OrderIndependentCompareEqual(Capture(*Fixture.Graph).Positions)
	);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2ContractExecRouteInstallTest,
	"Project.Unit Tests.GraphFormatter.StyleContract.Routing.ExecRouteInstall",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2ContractExecRouteInstallTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	// A backward exec wire needs a route. Its source is an exec output, which holds one link, so the
	// schema answers "break others" for the first knot.
	const auto RouteOnce = [this](const bool bReplaceExclusiveSourceLink, const TCHAR* Label)
	{
		FFixture Fixture;
		UK2Node_CustomEvent* Start = Fixture.AddEvent(TEXT("Start"), FVector2D(600.0, 0.0));
		UK2Node_CallFunction* Print =
			Fixture.AddCall(UKismetSystemLibrary::StaticClass(), TEXT("PrintString"), FVector2D(0.0, 0.0));
		if (!TestTrue(
				TEXT("the wire is linked"),
				Fixture.Connect(*Start, UEdGraphSchema_K2::PN_Then, *Print, UEdGraphSchema_K2::PN_Execute)
			))
		{
			return;
		}
		UEdGraphPin* Then = Start->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
		UEdGraphPin* Execute = Print->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
		FRerouteEdge Edge;
		Edge.OutputPin = Then;
		Edge.InputPin = Execute;
		Edge.OutputAnchor = FVector2D(700.0, 40.0);
		Edge.InputAnchor = FVector2D(0.0, 40.0);
		Edge.StableKey = TEXT("ExecRouteInstall.Edge");
		Edge.bExecution = true;
		FRerouteSettings Settings;
		Settings.bReplaceExclusiveSourceLink = bReplaceExclusiveSourceLink;
		const TSet<UEdGraphNode*> Scope = { Start, Print };
		const FReroutePlan Plan =
			FK2RerouteRouter::Plan(MakeArrayView(&Edge, 1), TConstArrayView<FRerouteObstacle>(), Scope, Settings, 16.0);
		if (!TestEqual(*FString::Printf(TEXT("%s: one route is planned"), Label), Plan.Routes.Num(), 1)) { return; }
		const FRerouteResult Result = FK2RerouteRouter::ApplyPlan(*Fixture.Graph, Plan);
		TestFalse(*FString::Printf(TEXT("%s: topology intact"), Label), Result.HasFatalError());
		TestEqual(*FString::Printf(TEXT("%s: the exec output keeps one link"), Label), Then->LinkedTo.Num(), 1);
		// Follow the chain from the exec output: it must end at the print's exec input.
		const UEdGraphPin* Current = Then->LinkedTo.IsEmpty() ? nullptr : Then->LinkedTo[0];
		int32 Knots = 0;
		while (Current != nullptr && Current->GetOwningNode()->IsA<UK2Node_Knot>() && Knots < 16)
		{
			++Knots;
			const UEdGraphPin* KnotOutput = CastChecked<UK2Node_Knot>(Current->GetOwningNode())->GetOutputPin();
			Current = KnotOutput->LinkedTo.Num() == 1 ? KnotOutput->LinkedTo[0] : nullptr;
		}
		TestTrue(*FString::Printf(TEXT("%s: the chain ends at the print"), Label), Current == Execute);
		if (bReplaceExclusiveSourceLink)
		{
			TestTrue(
				TEXT("with the setting on the route is installed"), Result.CreatedKnots > 0 && Knots == Result.CreatedKnots
			);
		}
		else
		{
			TestEqual(TEXT("with the setting off the schema rejects the route"), Result.CreatedKnots, 0);
			TestTrue(
				TEXT("with the setting off the rejection is reported"),
				Result.Diagnostics.ContainsByPredicate([](const FString& Line)
													   { return Line.Contains(TEXT("schema rejected")); })
			);
		}
	};
	RouteOnce(false, TEXT("off"));
	RouteOnce(true, TEXT("on"));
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

	It(TEXT("Given an input that reaches the earlier subsection only through another input when formatted then it belongs to the earlier subsection"),
	   [this]()
	   {
		   // P -> Q -> ReadA, and P -> ReadB directly. CustomA reads first (same band, entry name), so P
		   // and Q belong to CustomA's subsection, although P is authored next to ReadB.
		   FGraphSnapshot Snapshot;
		   Snapshot.Nodes.Add(MakeRoot(TEXT("CustomB"), EntryPointPriority::Event, FVector2D{ 0.0, 0.0 }));
		   Snapshot.Nodes.Add(MakeStatement(TEXT("ReadB"), FVector2D{ 400.0, 0.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
		   Snapshot.Nodes.Add(MakeRoot(TEXT("CustomA"), EntryPointPriority::Event, FVector2D{ 0.0, 800.0 }));
		   Snapshot.Nodes.Add(MakeStatement(TEXT("ReadA"), FVector2D{ 400.0, 800.0 }, FVector2D{ 224.0, 112.0 }, 1, 1));
		   Snapshot.Nodes.Add(MakeProvider(TEXT("P"), FVector2D{ 400.0, 150.0 }));
		   Snapshot.Nodes.Add(MakeProvider(TEXT("Q"), FVector2D{ 400.0, 950.0 }, FVector2D{ 160.0, 64.0 }, 1));
		   AddExec(Snapshot, TEXT("CustomB"), 0, TEXT("ReadB"));
		   AddExec(Snapshot, TEXT("CustomA"), 0, TEXT("ReadA"));
		   AddData(Snapshot, TEXT("P"), TEXT("Q"), 0);
		   AddData(Snapshot, TEXT("Q"), TEXT("ReadA"), 0);
		   AddData(Snapshot, TEXT("P"), TEXT("ReadB"), 0);
		   for (const bool bShuffled : { false, true })
		   {
			   const FLayoutPlan Plan =
				   BuildLayout(bShuffled ? WithShuffledPositions(Snapshot) : Snapshot, MakeDocumentSettings());
			   const FPlannedNodePosition* P = FindNode(Plan, TEXT("P"));
			   const FPlannedNodePosition* Q = FindNode(Plan, TEXT("Q"));
			   const FPlannedNodePosition* ReadA = FindNode(Plan, TEXT("ReadA"));
			   const FPlannedNodePosition* ReadB = FindNode(Plan, TEXT("ReadB"));
			   if (!TestTrue(TEXT("every node is planned"), P && Q && ReadA && ReadB)) { return; }
			   const TCHAR* Label = bShuffled ? TEXT("shuffled") : TEXT("authored");
			   TestEqual(*FString::Printf(TEXT("%s: Q belongs to CustomA"), Label), Q->ComponentIndex, ReadA->ComponentIndex);
			   TestEqual(*FString::Printf(TEXT("%s: P belongs to CustomA"), Label), P->ComponentIndex, ReadA->ComponentIndex);
			   TestTrue(
				   *FString::Printf(TEXT("%s: CustomA's subsection reads first"), Label),
				   ReadA->Position.Y < ReadB->Position.Y
			   );
		   }
	   });
}
} // namespace GraphFormatter::K2Layout::StyleContractTests

#endif
