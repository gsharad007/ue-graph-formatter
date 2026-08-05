/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2GraphFormatter.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Benchmark/GraphFormatterBenchmark.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/Blueprint.h"
#include "FormatterSettings.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditor.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2Node.h"
#include "Misc/AutomationTest.h"
#include "SGraphPanel.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/SWindow.h"

namespace GraphFormatter::K2::Tests
{
namespace LiveSlateRegressionPrivate
{
// This bounds retries while still allowing the off-screen graph window to receive normal Slate ticks.
constexpr int32 MaximumGeometryTickAttempts = 120;

[[nodiscard]]
UEdGraph* FindGraph(UBlueprint& Blueprint, const FName GraphName)
{
	TArray<UEdGraph*> Graphs;
	Blueprint.GetAllGraphs(Graphs);
	UEdGraph** Match = Graphs.FindByPredicate([GraphName](const UEdGraph* Graph)
											  { return Graph != nullptr && Graph->GetFName() == GraphName; });
	return Match != nullptr ? *Match : nullptr;
}

[[nodiscard]]
FString CaptureGraphState(const UEdGraph& Graph)
{
	TArray<FString> State;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr) { continue; }
		State.Add(
			FString::Printf(
				TEXT("%s|%s|%d|%d|%d|%d"),
				*Node->NodeGuid.ToString(EGuidFormats::Digits),
				*Node->GetClass()->GetPathName(),
				Node->NodePosX,
				Node->NodePosY,
				Node->NodeWidth,
				Node->NodeHeight
			)
		);
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
			{
				if (LinkedPin == nullptr) { continue; }
				State.Add(
					FString::Printf(
						TEXT("%s->%s"),
						*Pin->PinId.ToString(EGuidFormats::Digits),
						*LinkedPin->PinId.ToString(EGuidFormats::Digits)
					)
				);
			}
		}
	}
	State.Sort();
	return FString::Join(State, TEXT("\n"));
}

[[nodiscard]]
TArray<FString> CaptureTopology(const UEdGraph& Graph)
{
	TArray<FString> Links;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr) { continue; }
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
			{
				if (LinkedPin != nullptr)
				{
					Links.Add(
						Pin->PinId.ToString(EGuidFormats::Digits) + TEXT("->")
						+ LinkedPin->PinId.ToString(EGuidFormats::Digits)
					);
				}
			}
		}
	}
	Links.Sort();
	return Links;
}

[[nodiscard]]
TSet<UEdGraphNode*> BuildScope(UEdGraph& Graph)
{
	TSet<UEdGraphNode*> Scope;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		if (UEdGraphNode* Node = NodePointer.Get(); Node != nullptr && Node->IsA<UK2Node>()) { Scope.Add(Node); }
	}
	return Scope;
}

[[nodiscard]]
TMap<FGuid, FIntPoint> CaptureNodePositions(const UEdGraph& Graph)
{
	TMap<FGuid, FIntPoint> Positions;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr) { Positions.Add(Node->NodeGuid, FIntPoint(Node->NodePosX, Node->NodePosY)); }
	}
	return Positions;
}

[[nodiscard]]
FString DescribePositionChanges(const UEdGraph& Graph, const TMap<FGuid, FIntPoint>& Before)
{
	TArray<FString> Changes;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		const FIntPoint* Previous = Node != nullptr ? Before.Find(Node->NodeGuid) : nullptr;
		if (Node == nullptr || Previous == nullptr || *Previous == FIntPoint(Node->NodePosX, Node->NodePosY))
		{
			continue;
		}
		Changes.Add(
			FString::Printf(TEXT("%s (%d,%d)->(%d,%d)"), *Node->GetName(), Previous->X, Previous->Y, Node->NodePosX, Node->NodePosY)
		);
	}
	Changes.Sort();
	return Changes.IsEmpty() ? TEXT("none") : FString::Join(Changes, TEXT(", "));
}

[[nodiscard]]
FString DescribeResult(const FK2FormatResult& Result)
{
	FString Description = Result.Message;
	if (!Result.Diagnostics.IsEmpty())
	{
		Description += TEXT(" Diagnostics: ") + FString::Join(Result.Diagnostics, TEXT(" | "));
	}
	return Description;
}

class FLoomLiftCatWalkLiveSlateState
{
public:
	FLoomLiftCatWalkLiveSlateState(
		UBlueprint& InSourceBlueprint,
		UBlueprint& InWorkingBlueprint,
		UFormatterSettings& InSettings,
		UEdGraph& InWorkingGraph,
		FString InSourceState,
		const bool bInSourcePackageWasDirty
	)
		: SourceBlueprint(&InSourceBlueprint)
		, WorkingBlueprint(&InWorkingBlueprint)
		, Settings(&InSettings)
		, WorkingGraph(&InWorkingGraph)
		, SourceState(MoveTemp(InSourceState))
		, bSourcePackageWasDirty(bInSourcePackageWasDirty)
		, TopologyBefore(CaptureTopology(InWorkingGraph))
		, InitialNodeCount(InWorkingGraph.Nodes.Num())
		, InitialNodePositions(CaptureNodePositions(InWorkingGraph))
		, Scope(BuildScope(InWorkingGraph))
	{
	}

	~FLoomLiftCatWalkLiveSlateState() { CloseWindow(); }

	bool OpenWindow(FAutomationTestBase& Test)
	{
		if (!FSlateApplication::IsInitialized())
		{
			Test.AddError(TEXT("Slate is not initialized; live GraphFormatter geometry cannot be captured."));
			return false;
		}
		if (!FK2GraphFormatter::CanFormat(*WorkingGraph, Scope))
		{
			Test.AddError(TEXT("The transient LoomLiftCatWalk EventGraph is not a supported K2 formatting scope."));
			return false;
		}

		SAssignNew(GraphEditor, SGraphEditor)
			.GraphToEdit(WorkingGraph)
			.IsEditable(true)
			.DisplayAsReadOnly(false)
			.ShowGraphStateOverlay(false);
		Window = SNew(SWindow)
					 .Title(FText::FromString(TEXT("GraphFormatter LoomLiftCatWalk live-geometry regression")))
					 .ClientSize(FVector2D(1600.0, 900.0))
					 .SupportsMaximize(false)
					 .SupportsMinimize(false);
		Window->SetContent(GraphEditor.ToSharedRef());
		FSlateApplication::Get().AddWindow(Window.ToSharedRef());
		return true;
	}

	bool Update(FAutomationTestBase& Test)
	{
		if (!GraphEditor.IsValid()) { return true; }
		SGraphPanel* Panel = GraphEditor->GetGraphPanel();
		if (Panel == nullptr) { return RetryOrFail(Test, TEXT("The live graph editor has no graph panel.")); }
		Panel->Update();
		if (!bRequestedZoomToFit)
		{
			GraphEditor->ZoomToFit(false);
			bRequestedZoomToFit = true;
			return false;
		}
		if (!FSlateApplication::Get().IsTicking())
		{
			// EditorCommandServer-driven automation advances latent commands without guaranteeing
			// that this auxiliary window is painted. A widgets-only Slate tick produces the real
			// node and pin geometry which this regression is specifically intended to exercise.
			FSlateApplication::Get().Tick(ESlateTickType::Widgets);
		}

		const FGraphGeometrySnapshot Geometry = FGraphGeometrySnapshot::Capture(*Panel);
		FString GeometryError;
		if (!Benchmark::FGraphFormatterBenchmark::ValidateGeometryForComparison(*WorkingGraph, Geometry, GeometryError))
		{
			return RetryOrFail(Test, GeometryError);
		}

		if (Stage == EStage::InitialFormat)
		{
			const FK2FormatResult FirstResult =
				FK2GraphFormatter::Format(*GraphEditor, *WorkingGraph, Geometry, Scope, false, *Settings);
			const FString ResultDescription = DescribeResult(FirstResult);
			Test.AddInfo(TEXT("First live formatting pass: ") + ResultDescription);
			Test.AddInfo(TEXT("First live formatting moves: ") + DescribePositionChanges(*WorkingGraph, InitialNodePositions));
			Test.TestFalse(
				*FString::Printf(TEXT("the live EventGraph is not safety-rejected: %s"), *ResultDescription),
				FirstResult.bSafetyRejected
			);
			Test.TestEqual(
				*FString::Printf(TEXT("the live EventGraph produces a formatted layout: %s"), *ResultDescription),
				FirstResult.Status,
				EK2FormatStatus::Formatted
			);
			Test.TestTrue(
				*FString::Printf(TEXT("the live EventGraph performs useful node movement: %s"), *ResultDescription),
				FirstResult.MovedNodeCount > 0
			);
			Test.TestEqual(
				TEXT("the first live-geometry pass preserves the physical node count"), WorkingGraph->Nodes.Num(), InitialNodeCount
			);
			Test.TestTrue(
				TEXT("the first live-geometry pass preserves every pin link"), CaptureTopology(*WorkingGraph) == TopologyBefore
			);
			if (FirstResult.bSafetyRejected || FirstResult.Status != EK2FormatStatus::Formatted
				|| FirstResult.MovedNodeCount <= 0)
			{
				CloseWindow();
				return true;
			}

			Stage = EStage::FixedPointCheck;
			FirstPassPositions = CaptureNodePositions(*WorkingGraph);
			GeometryTickAttempts = 0;
			bRequestedZoomToFit = false;
			return false;
		}

		const FK2FormatResult SecondResult =
			FK2GraphFormatter::Format(*GraphEditor, *WorkingGraph, Geometry, Scope, false, *Settings);
		const FString ResultDescription = DescribeResult(SecondResult);
		Test.TestFalse(
			*FString::Printf(TEXT("the fixed-point pass is not safety-rejected: %s"), *ResultDescription),
			SecondResult.bSafetyRejected
		);
		Test.TestEqual(
			*FString::Printf(TEXT("the live EventGraph reaches a no-change fixed point: %s"), *ResultDescription),
			SecondResult.Status,
			EK2FormatStatus::NoChanges
		);
		Test.TestEqual(
			*FString::Printf(
				TEXT("the fixed-point pass moves no nodes; changed: %s"),
				*DescribePositionChanges(*WorkingGraph, FirstPassPositions)
			),
			SecondResult.MovedNodeCount,
			0
		);
		Test.TestTrue(TEXT("the fixed-point pass preserves every pin link"), CaptureTopology(*WorkingGraph) == TopologyBefore);
		if (UEdGraph* CurrentSourceGraph = FindGraph(*SourceBlueprint, TEXT("EventGraph")))
		{
			Test.TestEqual(
				TEXT("the source EventGraph remains untouched"), CaptureGraphState(*CurrentSourceGraph), SourceState
			);
		}
		else
		{
			Test.AddError(TEXT("The source EventGraph disappeared during the live-geometry regression."));
		}
		if (UPackage* SourcePackage = SourceBlueprint->GetOutermost())
		{
			Test.TestEqual(
				TEXT("the source Blueprint package keeps its original dirty state"), SourcePackage->IsDirty(), bSourcePackageWasDirty
			);
		}
		CloseWindow();
		return true;
	}

private:
	enum class EStage : uint8
	{
		InitialFormat,
		FixedPointCheck,
	};

	bool RetryOrFail(FAutomationTestBase& Test, const FString& Error)
	{
		LastGeometryError = Error;
		++GeometryTickAttempts;
		if (GeometryTickAttempts < MaximumGeometryTickAttempts) { return false; }
		Test.AddError(
			FString::Printf(
				TEXT("Live GraphFormatter geometry did not become ready after %d Slate ticks: %s"),
				MaximumGeometryTickAttempts,
				*LastGeometryError
			)
		);
		CloseWindow();
		return true;
	}

	void CloseWindow()
	{
		if (Window.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().DestroyWindowImmediately(Window.ToSharedRef());
		}
		GraphEditor.Reset();
		Window.Reset();
	}

	TStrongObjectPtr<UBlueprint> SourceBlueprint;
	TStrongObjectPtr<UBlueprint> WorkingBlueprint;
	TStrongObjectPtr<UFormatterSettings> Settings;
	UEdGraph* WorkingGraph = nullptr;
	FString SourceState;
	bool bSourcePackageWasDirty = false;
	TArray<FString> TopologyBefore;
	int32 InitialNodeCount = 0;
	TMap<FGuid, FIntPoint> InitialNodePositions;
	TMap<FGuid, FIntPoint> FirstPassPositions;
	TSet<UEdGraphNode*> Scope;
	TSharedPtr<SGraphEditor> GraphEditor;
	TSharedPtr<SWindow> Window;
	EStage Stage = EStage::InitialFormat;
	int32 GeometryTickAttempts = 0;
	bool bRequestedZoomToFit = false;
	FString LastGeometryError;
};

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(
	FLoomLiftCatWalkLiveSlateCommand, TSharedPtr<FLoomLiftCatWalkLiveSlateState>, State, FAutomationTestBase*, Test
);

bool FLoomLiftCatWalkLiveSlateCommand::Update()
{ return State.IsValid() && Test != nullptr ? State->Update(*Test) : true; }
} // namespace LiveSlateRegressionPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoomLiftCatWalkLiveSlateRegressionTest,
	"Project.Unit Tests.GraphFormatter.K2.LiveSlate.LoomLiftCatWalkEventGraph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter
)

bool FLoomLiftCatWalkLiveSlateRegressionTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UBlueprint* SourceBlueprint = LoadObject<UBlueprint>(
		nullptr, TEXT("/Game/Development/LoomCradle/Blueprints/BP_LoomLiftCatWalk.BP_LoomLiftCatWalk")
	);
	if (!TestNotNull(TEXT("loads BP_LoomLiftCatWalk"), SourceBlueprint)) { return false; }
	UEdGraph* SourceGraph = LiveSlateRegressionPrivate::FindGraph(*SourceBlueprint, TEXT("EventGraph"));
	if (!TestNotNull(TEXT("finds BP_LoomLiftCatWalk.EventGraph"), SourceGraph)) { return false; }
	const FString SourceState = LiveSlateRegressionPrivate::CaptureGraphState(*SourceGraph);
	UPackage* SourcePackage = SourceBlueprint->GetOutermost();
	const bool bSourcePackageWasDirty = SourcePackage != nullptr && SourcePackage->IsDirty();

	const FName WorkingBlueprintName =
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("GF_LiveSlate_BP_LoomLiftCatWalk"));
	UBlueprint* WorkingBlueprint =
		DuplicateObject<UBlueprint>(SourceBlueprint, GetTransientPackage(), WorkingBlueprintName);
	if (!TestNotNull(TEXT("creates a transient BP_LoomLiftCatWalk copy"), WorkingBlueprint)) { return false; }
	WorkingBlueprint->ClearFlags(RF_Public | RF_Standalone);
	WorkingBlueprint->SetFlags(RF_Transient | RF_Transactional);
	UEdGraph* WorkingGraph = LiveSlateRegressionPrivate::FindGraph(*WorkingBlueprint, TEXT("EventGraph"));
	if (!TestNotNull(TEXT("finds the transient EventGraph"), WorkingGraph)) { return false; }

	UFormatterSettings* Settings = NewObject<UFormatterSettings>(GetTransientPackage());
	Settings->bEnableK2Formatter = true;
	Settings->bUseProjectFormattingStyle = true;
	const TSharedPtr<LiveSlateRegressionPrivate::FLoomLiftCatWalkLiveSlateState> State =
		MakeShared<LiveSlateRegressionPrivate::FLoomLiftCatWalkLiveSlateState>(
			*SourceBlueprint, *WorkingBlueprint, *Settings, *WorkingGraph, SourceState, bSourcePackageWasDirty
		);
	if (!State->OpenWindow(*this)) { return false; }
	ADD_LATENT_AUTOMATION_COMMAND(LiveSlateRegressionPrivate::FLoomLiftCatWalkLiveSlateCommand(State, this));
	return true;
}
} // namespace GraphFormatter::K2::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
