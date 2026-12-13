/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2GraphFormatter.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptBlueprint.h"
#include "Engine/World.h"
#include "FormatterSettings.h"
#include "GraphFormattingStyle.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2InputWire.h"
#include "K2/TransientBlueprintCopy.h"
#include "K2Node.h"
#include "K2Node_Knot.h"
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace GraphFormatter::K2::Tests::FallbackShape
{
namespace
{
constexpr double Cell = 128.0;
constexpr double ExtentSlack = 16.0 * Cell;
constexpr double InputSlack = 4.0 * Cell;

struct FCase
{
	const TCHAR* Label;
	const TCHAR* ObjectPath;
	const TCHAR* GraphName;
};

const FCase Cases[] = {
	{ TEXT("PauseMenuCycleDoesNotWiden"),   TEXT("/Game/Tests/UI/Test_PauseMenu.Test_PauseMenu"), TEXT("EventGraph") },
	{ TEXT("EvaSuitInputsStayWithReaders"), TEXT("/Game/Blueprints/Eva/BP_EvaSuit.BP_EvaSuit"),   TEXT("EventGraph") },
};

[[nodiscard]]
bool IsLaidOut(const UEdGraphNode& Node)
{ return !Node.IsA<UEdGraphNode_Comment>() && !Node.IsA<UK2Node_Knot>(); }

[[nodiscard]]
FVector2D NodeSize(const UEdGraphNode& Node, const FGraphGeometrySnapshot& Geometry)
{
	if (const FGraphNodeGeometrySnapshot* Measured = Geometry.FindNode(&Node);
		Measured != nullptr && Measured->Bounds.IsSet())
	{
		const FSlateRect& Bounds = Measured->Bounds.GetValue();
		return FVector2D(Bounds.Right - Bounds.Left, Bounds.Bottom - Bounds.Top);
	}
	return FVector2D(FMath::Max(1, Node.NodeWidth), FMath::Max(1, Node.NodeHeight));
}

[[nodiscard]]
FVector2D Extent(const UEdGraph& Graph, const TMap<FName, FVector2D>& Positions, const FGraphGeometrySnapshot& Geometry)
{
	FBox2D Bounds(EForceInit::ForceInit);
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = Pointer.Get();
		const FVector2D* Position = Node != nullptr ? Positions.Find(Node->GetFName()) : nullptr;
		if (Position == nullptr || !IsLaidOut(*Node)) { continue; }
		Bounds += FBox2D(*Position, *Position + NodeSize(*Node, Geometry));
	}
	return Bounds.bIsValid ? Bounds.GetSize() : FVector2D::ZeroVector;
}

[[nodiscard]]
TMap<FName, FVector2D> CapturePositions(const UEdGraph& Graph)
{
	TMap<FName, FVector2D> Positions;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		if (const UEdGraphNode* Node = Pointer.Get())
		{
			Positions.Add(Node->GetFName(), FVector2D(Node->NodePosX, Node->NodePosY));
		}
	}
	return Positions;
}

[[nodiscard]]
UEdGraph* FindGraph(UBlueprint& Blueprint, const TCHAR* Name)
{
	TArray<UEdGraph*> Graphs;
	Blueprint.GetAllGraphs(Graphs);
	UEdGraph** Match =
		Graphs.FindByPredicate([Name](const UEdGraph* Graph) { return Graph != nullptr && Graph->GetName() == Name; });
	return Match != nullptr ? *Match : nullptr;
}
} // namespace

IMPLEMENT_COMPLEX_AUTOMATION_TEST(
	FK2FallbackShapeTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.FallbackShape",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

void FK2FallbackShapeTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const FCase& Case : Cases)
	{
		OutBeautifiedNames.Add(Case.Label);
		OutTestCommands.Add(Case.Label);
	}
}

bool FK2FallbackShapeTest::RunTest(const FString& Parameters)
{
	const FCase* Case = nullptr;
	for (const FCase& Candidate : Cases)
	{
		if (Parameters == Candidate.Label) { Case = &Candidate; }
	}
	if (Case == nullptr)
	{
		AddError(FString::Printf(TEXT("Unknown fallback shape case '%s'."), *Parameters));
		return false;
	}
	UObject* Loaded = LoadObject<UObject>(nullptr, Case->ObjectPath);
	UBlueprint* Source = Cast<UBlueprint>(Loaded);
	if (const UWorld* World = Cast<UWorld>(Loaded); World != nullptr && World->PersistentLevel != nullptr)
	{
		Source = World->PersistentLevel->GetLevelScriptBlueprint(true);
	}
	if (Source == nullptr)
	{
		AddError(FString::Printf(TEXT("Could not load '%s'."), Case->ObjectPath));
		return false;
	}
	const TStrongObjectPtr<UBlueprint> Working(DuplicateBlueprintKeepingName(*Source, TEXT("FallbackShape")));
	UEdGraph* Graph = Working.IsValid() ? FindGraph(*Working.Get(), Case->GraphName) : nullptr;
	if (Graph == nullptr)
	{
		AddError(FString::Printf(TEXT("'%s' has no graph '%s'."), Case->ObjectPath, Case->GraphName));
		return false;
	}

	TSet<UEdGraphNode*> Scope;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph->Nodes)
	{
		if (UEdGraphNode* Node = Pointer.Get()) { Scope.Add(Node); }
	}
	const FGraphFormattingStyle::FScopedRuleOverride Override(
		FString::Printf(
			TEXT(
				"CellSize = %d\nEventGroupDataFlow = ShiftRight\nLayoutMode = "
				"PreserveHumanLayout\nPreserveLayoutMethod = "
				"MinimalMoves\nWireModel = Straight"
			),
			static_cast<int32>(Cell)
		)
	);
	FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Graph);
	Geometry.Status = EGraphGeometrySnapshotStatus::Ready;
	const TMap<FName, FVector2D> Authored = CapturePositions(*Graph);

	const EK2WireRouting WireRouting =
		FGraphFormattingStyle::LoadForGraph(*Graph).bRouteWiresOnFormat ? EK2WireRouting::Route : EK2WireRouting::Keep;
	const FK2FormatResult Result = FK2GraphFormatter::Format(*Graph, Geometry, Scope, WireRouting);
	AddInfo(
		FString::Printf(TEXT("format: %s Diagnostics: %s"), *Result.Message, *FString::Join(Result.Diagnostics, TEXT(" | ")))
	);
	TestTrue(
		TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted || Result.Status == EK2FormatStatus::NoChanges
	);
	TestTrue(
		TEXT("the primary layout is rejected and the conservative fallback is adopted"),
		Result.ConservativeFallback == EK2FallbackOutcome::Adopted
	);
	TestTrue(
		*FString::Printf(
			TEXT("the fallback measures its start with the style's wire model, so it tries moves (%d tried)"),
			Result.FallbackEvaluatedStepCount
		),
		Result.FallbackEvaluatedStepCount > 0
	);
	const TMap<FName, FVector2D> After = CapturePositions(*Graph);
	TMap<FName, FVector2D> Primary = Authored;
	Primary.Append(Result.PrimaryCandidatePositions);

	const FVector2D AuthoredExtent = Extent(*Graph, Authored, Geometry);
	const FVector2D PrimaryExtent = Extent(*Graph, Primary, Geometry);
	const FVector2D AfterExtent = Extent(*Graph, After, Geometry);
	const FVector2D Limit = FVector2D::Max(AuthoredExtent, PrimaryExtent) + FVector2D(ExtentSlack);
	AddInfo(
		FString::Printf(
			TEXT("extent authored %.0fx%.0f primary %.0fx%.0f after %.0fx%.0f"),
			AuthoredExtent.X,
			AuthoredExtent.Y,
			PrimaryExtent.X,
			PrimaryExtent.Y,
			AfterExtent.X,
			AfterExtent.Y
		)
	);
	TestTrue(TEXT("the layout is no wider than its authored and formatted layouts allow"), AfterExtent.X <= Limit.X);
	TestTrue(TEXT("the layout is no taller than its authored and formatted layouts allow"), AfterExtent.Y <= Limit.Y);

	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph->Nodes)
	{
		const UEdGraphNode* Input = Pointer.Get();
		if (Input == nullptr || !IsStackedInputSource(*Input)) { continue; }
		for (const UEdGraphPin* OutputPin : Input->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* InputPin : OutputPin->LinkedTo)
			{
				const UEdGraphNode* Reader = InputPin != nullptr ? InputPin->GetOwningNodeUnchecked() : nullptr;
				if (Reader == nullptr || Reader->IsA<UK2Node_Knot>()) { continue; }
				const auto Distance = [Input, Reader](const TMap<FName, FVector2D>& Positions)
				{
					return FVector2D::Distance(
						Positions.FindChecked(Input->GetFName()), Positions.FindChecked(Reader->GetFName())
					);
				};
				const double Allowed = FMath::Max(Distance(Authored), Distance(Primary)) + InputSlack
									 + NodeSize(*Input, Geometry).Size() + NodeSize(*Reader, Geometry).Size();
				TestTrue(
					*FString::Printf(
						TEXT("input '%s' stays near its reader '%s' (%.0f, allowed %.0f)"),
						*Input->GetName(),
						*Reader->GetName(),
						Distance(After),
						Allowed
					),
					Distance(After) <= Allowed
				);
			}
		}
	}
	return true;
}

namespace
{
constexpr const TCHAR* UnprovenMarker = TEXT("Could not prove the conservative layout is a fixed point");
constexpr const TCHAR* TrialBudgetMarker = TEXT("a trial move exhausted its work budget");

struct FBudgetRun
{
	int32 Budget = 0;
	EK2FallbackOutcome Outcome = EK2FallbackOutcome::NotTried;
	bool bUnproven = false;
	bool bTrialBudget = false;
};

[[nodiscard]]
TOptional<FBudgetRun> FormatWithBudget(const FCase& Case, const int32 Budget)
{
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, Case.ObjectPath);
	if (Source == nullptr) { return {}; }
	const TStrongObjectPtr<UBlueprint> Working(DuplicateBlueprintKeepingName(*Source, TEXT("FallbackBudget")));
	UEdGraph* Graph = Working.IsValid() ? FindGraph(*Working.Get(), Case.GraphName) : nullptr;
	if (Graph == nullptr) { return {}; }
	TSet<UEdGraphNode*> Scope;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph->Nodes)
	{
		if (UEdGraphNode* Node = Pointer.Get()) { Scope.Add(Node); }
	}
	const FGraphFormattingStyle::FScopedRuleOverride Override(
		FString::Printf(
			TEXT(
				"CellSize = %d\nEventGroupDataFlow = ShiftRight\nLayoutMode = PreserveHumanLayout\n"
				"PreserveLayoutMethod = MinimalMoves\nWireModel = Straight\nRequireStableResult = true\n"
				"WorkBudgetPerPass = %d"
			),
			static_cast<int32>(Cell),
			Budget
		)
	);
	FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Graph);
	Geometry.Status = EGraphGeometrySnapshotStatus::Ready;
	const EK2WireRouting WireRouting =
		FGraphFormattingStyle::LoadForGraph(*Graph).bRouteWiresOnFormat ? EK2WireRouting::Route : EK2WireRouting::Keep;
	const FK2FormatResult Result = FK2GraphFormatter::Format(*Graph, Geometry, Scope, WireRouting);
	const auto Mentions = [&Result](const TCHAR* Text)
	{
		return Result.Diagnostics.ContainsByPredicate([Text](const FString& Line) { return Line.Contains(Text); });
	};
	return FBudgetRun{ Budget, Result.ConservativeFallback, Mentions(UnprovenMarker), Mentions(TrialBudgetMarker) };
}
} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2FallbackBudgetTest,
	"Project.Unit Tests.GraphFormatter.K2Corpus.FallbackBudget.UnprovenFixedPointIsNeverAdopted",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags::EditorContext
)

bool FK2FallbackBudgetTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	const FCase& Case = Cases[1];
	// WHY: the budget at which a trial move exhausts while the starting evaluation still fits sits in a narrow band.
	TArray<int32> Budgets = { 1000, 2000, 4000, 1000000 };
	for (int32 Budget = 8000; Budget <= 16000; Budget += 250)
	{
		Budgets.Add(Budget);
	}
	int32 TrialBudgetRuns = 0;
	for (const int32 Budget : Budgets)
	{
		const TOptional<FBudgetRun> Run = FormatWithBudget(Case, Budget);
		if (!TestTrue(*FString::Printf(TEXT("budget %d: the case loads"), Budget), Run.IsSet())) { return false; }
		AddInfo(
			FString::Printf(
				TEXT("budget %d: outcome %d, unproven %d, trial-budget %d"),
				Budget,
				static_cast<int32>(Run->Outcome),
				Run->bUnproven ? 1 : 0,
				Run->bTrialBudget ? 1 : 0
			)
		);
		TestFalse(
			*FString::Printf(TEXT("budget %d: a fixed point that was not proven is never adopted under RequireStableResult"), Budget),
			Run->bUnproven && Run->Outcome == EK2FallbackOutcome::Adopted
		);
		TrialBudgetRuns += Run->bTrialBudget ? 1 : 0;
	}
	TestTrue(
		TEXT("some budget lets a trial move exhaust it, so the trial-budget path is exercised"), TrialBudgetRuns > 0
	);
	return true;
}
} // namespace GraphFormatter::K2::Tests::FallbackShape

#endif
