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

/**
 * Regressions found by the touched_3mo scorecard (Docs/READABILITY_SCORE.md). Both graphs reject
 * their primary layout and take the conservative fallback:
 * - Test_PauseMenu.EventGraph: an execution cycle made the right-side spacing shift carry the node
 *   its gap is measured from, so the shift was repeated until the graph was 181,000 units wide.
 * - BP_EvaSuit.EventGraph: inputs moved to their primary positions while their readers stayed
 *   authored, leaving inputs 15,000 units from their readers.
 * The oracle measures node positions and detached sizes directly, independently of the formatter's
 * own fallback limits.
 */
namespace GraphFormatter::K2::Tests::FallbackShape
{
namespace
{
constexpr double Cell = 128.0;
/** Generous bounds: the defects were 30x and 60x past them. */
constexpr double ExtentSlack = 16.0 * Cell;
constexpr double InputSlack = 4.0 * Cell;

struct FCase
{
	const TCHAR* Label;
	const TCHAR* ObjectPath;
	const TCHAR* GraphName;
};

const FCase Cases[] = {
	// A test map: its level script Blueprint holds the graph.
	{ TEXT("PauseMenuCycleDoesNotWiden"),   TEXT("/Game/Tests/UI/Test_PauseMenu.Test_PauseMenu"), TEXT("EventGraph") },
	{ TEXT("EvaSuitInputsStayWithReaders"), TEXT("/Game/Blueprints/Eva/BP_EvaSuit.BP_EvaSuit"),   TEXT("EventGraph") },
};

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
	const TStrongObjectPtr<UFormatterSettings> Settings(MakeSettings());
	// The scorecard run that found both defects used this rule.
	const FGraphFormattingStyle::FScopedRuleOverride Override(TEXT("SubsectionDataFlow = ShiftRight"));
	FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::CaptureDetached(*Graph);
	Geometry.Status = EGraphGeometrySnapshotStatus::Ready;
	const TMap<FName, FVector2D> Authored = CapturePositions(*Graph);

	const bool bRouteWires = FGraphFormattingStyle::Load(*Settings.Get()).bRouteWiresOnFormat;
	const FK2FormatResult Result = FK2GraphFormatter::Format(*Graph, Geometry, Scope, bRouteWires, *Settings.Get());
	AddInfo(FString::Printf(TEXT("format: %s"), *Result.Message));
	TestTrue(
		TEXT("the graph is formatted"), Result.Status == EK2FormatStatus::Formatted || Result.Status == EK2FormatStatus::NoChanges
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
} // namespace GraphFormatter::K2::Tests::FallbackShape

#endif
