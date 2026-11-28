/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2GraphFormatter.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "Engine/Blueprint.h"
#include "FormatterSettings.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditor.h"
#include "HAL/FileManager.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/TransientBlueprintCopy.h"
#include "K2Node.h"
#include "K2Node_Knot.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "NodeFactory.h"
#include "SGraphNode.h"
#include "SGraphPanel.h"
#include "SGraphPin.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/SWindow.h"

/**
 * Measures whether the node sizes the formatter reads match what the editor draws.
 *
 * Ground truth is each node's Slate geometry captured at 1:1 zoom while the node is fully inside the
 * view. The probe compares it with the sizes captured at zoom-to-fit (what a user pressing Format on
 * a zoomed-out graph gets) and the persisted/fallback sizes headless runs use, then formats copies
 * with each geometry and counts overlaps and wires under nodes against the true sizes.
 */
namespace GraphFormatter::K2::Tests
{
namespace NodeSizeAccuracyPrivate
{
constexpr double ViewWidth = 1600.0;
constexpr double ViewHeight = 900.0;
constexpr double ViewMargin = 64.0;
constexpr int32 TicksPerView = 4;
constexpr int32 MaximumTicks = 4000;
constexpr double SizeTolerance = 8.0;
constexpr double FallbackWidth = 160.0;
constexpr double FallbackHeight = 80.0;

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
bool IsMeasured(const UEdGraphNode* Node)
{ return Node != nullptr && !Node->IsA<UEdGraphNode_Comment>(); }

[[nodiscard]]
FVector2D BoundsSize(const FSlateRect& Rect)
{ return FVector2D(Rect.Right - Rect.Left, Rect.Bottom - Rect.Top); }

[[nodiscard]]
FVector2D PersistedOrFallbackSize(const UEdGraphNode& Node)
{
	if (Node.IsA<UK2Node_Knot>()) { return FVector2D(42.0, 24.0); }
	return FVector2D(
		Node.NodeWidth >= 2 ? Node.NodeWidth : FallbackWidth, Node.NodeHeight >= 2 ? Node.NodeHeight : FallbackHeight
	);
}

[[nodiscard]]
const TCHAR* SizeSourceName(const EGraphNodeSizeSource Source)
{
	switch (Source)
	{
		case EGraphNodeSizeSource::DetachedWidget:
			return TEXT("detached");
		case EGraphNodeSizeSource::SlateGeometry:
			return TEXT("slate");
		case EGraphNodeSizeSource::DesiredSize:
			return TEXT("desired");
		case EGraphNodeSizeSource::PersistedNode:
			return TEXT("persisted");
		default:
			return TEXT("unavailable");
	}
}

struct FTrueNode
{
	FVector2D Size = FVector2D::ZeroVector;
	TMap<FName, FVector2D> PinOffsets;
	bool bStable = true;
};

struct FLayoutDefects
{
	int32 Overlaps = 0;
	int32 WiresUnderNodes = 0;
	int32 HiddenOverlaps = 0;
	/** Row-sharing neighbours closer than one layout cell (128) horizontally. */
	int32 TightGaps = 0;
	int32 HiddenTightGaps = 0;
};

constexpr double LayoutCell = 128.0;

class FNodeSizeProbe
{
public:
	FNodeSizeProbe(UBlueprint& InWorking, UEdGraph& InGraph, UFormatterSettings& InSettings, FString InLabel)
		: Working(&InWorking)
		, Settings(&InSettings)
		, Graph(&InGraph)
		, Label(MoveTemp(InLabel))
	{
	}

	~FNodeSizeProbe() { CloseWindow(); }

	bool Open(FAutomationTestBase& Test)
	{
		if (!FSlateApplication::IsInitialized())
		{
			Test.AddError(TEXT("Slate is not initialized."));
			return false;
		}
		SAssignNew(Editor, SGraphEditor).GraphToEdit(Graph).IsEditable(true).ShowGraphStateOverlay(false);
		Window = SNew(SWindow)
					 .Title(FText::FromString(TEXT("GraphFormatter node-size probe")))
					 .ClientSize(FVector2D(ViewWidth, ViewHeight))
					 .SupportsMaximize(false)
					 .SupportsMinimize(false);
		Window->SetContent(Editor.ToSharedRef());
		FSlateApplication::Get().AddWindow(Window.ToSharedRef());
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph->Nodes)
		{
			if (IsMeasured(Pointer.Get())) { Nodes.Add(Pointer.Get()); }
		}
		BuildViews();
		return true;
	}

	bool Update(FAutomationTestBase& Test)
	{
		if (!Editor.IsValid()) { return true; }
		if (++TotalTicks > MaximumTicks)
		{
			Test.AddError(FString::Printf(TEXT("%s: probe exceeded %d ticks."), *Label, MaximumTicks));
			CloseWindow();
			return true;
		}
		SGraphPanel* Panel = Editor->GetGraphPanel();
		if (Panel == nullptr) { return false; }
		Panel->Update();
		if (!FSlateApplication::Get().IsTicking()) { FSlateApplication::Get().Tick(ESlateTickType::Widgets); }

		if (Stage == EStage::ZoomToFit)
		{
			if (StageTicks == 0) { Editor->ZoomToFit(false); }
			if (++StageTicks < TicksPerView * 4) { return false; }
			FitGeometry = FGraphGeometrySnapshot::Capture(*Panel);
			FitZoom = Panel->GetZoomAmount();
			FitLod = static_cast<int32>(Panel->GetCurrentLOD());
			Stage = EStage::Truth;
			StageTicks = 0;
			return false;
		}

		if (Stage == EStage::Truth)
		{
			if (ViewIndex >= Views.Num())
			{
				Finish(Test);
				CloseWindow();
				return true;
			}
			const FVector2D View = Views[ViewIndex];
			if (StageTicks == 0) { Editor->SetViewLocation(FVector2f(View), 1.0f); }
			++StageTicks;
			if (StageTicks == TicksPerView)
			{
				FirstPassSizes = ReadRenderedSizes(*Panel);
				TruthZoom = Panel->GetZoomAmount();
				TruthLod = static_cast<int32>(Panel->GetCurrentLOD());
			}
			if (StageTicks < TicksPerView * 2) { return false; }
			RecordView(*Panel, View);
			StageTicks = 0;
			++ViewIndex;
		}
		return false;
	}

private:
	enum class EStage : uint8
	{
		ZoomToFit,
		Truth,
	};

	void BuildViews()
	{
		FBox2D Bounds(ForceInit);
		for (const UEdGraphNode* Node : Nodes)
		{
			const FVector2D Position(Node->NodePosX, Node->NodePosY);
			Bounds += Position;
			Bounds += Position + PersistedOrFallbackSize(*Node) * 3.0;
		}
		const double StepX = ViewWidth - ViewMargin * 2.0 - 640.0;
		const double StepY = ViewHeight - ViewMargin * 2.0 - 320.0;
		for (double Y = Bounds.Min.Y - ViewMargin * 2.0; Y < Bounds.Max.Y; Y += StepY)
		{
			for (double X = Bounds.Min.X - ViewMargin * 2.0; X < Bounds.Max.X; X += StepX)
			{
				Views.Add(FVector2D(X, Y));
			}
		}
	}

	/** The panel's own widget geometry: what the editor actually draws, independent of Capture. */
	[[nodiscard]]
	TMap<const UEdGraphNode*, FVector2D> ReadRenderedSizes(const SGraphPanel& Panel) const
	{
		TMap<const UEdGraphNode*, FVector2D> Sizes;
		for (const UEdGraphNode* Node : Nodes)
		{
			if (const TSharedPtr<SGraphNode> Widget = Panel.GetNodeWidgetFromGuid(Node->NodeGuid))
			{
				Sizes.Add(Node, FVector2D(Widget->GetTickSpaceGeometry().GetLocalSize()));
			}
		}
		return Sizes;
	}

	void RecordView(const SGraphPanel& Panel, const FVector2D View)
	{
		const FBox2D Visible(View + FVector2D(ViewMargin), View + FVector2D(ViewWidth, ViewHeight) - FVector2D(ViewMargin));
		for (UEdGraphNode* Node : Nodes)
		{
			if (Truth.Contains(Node)) { continue; }
			const TSharedPtr<SGraphNode> Widget = Panel.GetNodeWidgetFromGuid(Node->NodeGuid);
			if (!Widget.IsValid()) { continue; }
			const FGeometry& NodeGeometry = Widget->GetTickSpaceGeometry();
			const FVector2D Size(NodeGeometry.GetLocalSize());
			const FVector2D Position(Node->NodePosX, Node->NodePosY);
			if (Size.X < 2.0 || Size.Y < 2.0 || !Visible.IsInside(Position) || !Visible.IsInside(Position + Size))
			{
				continue;
			}
			FTrueNode& Entry = Truth.Add(Node);
			Entry.Size = Size;
			const FVector2D* Earlier = FirstPassSizes.Find(Node);
			Entry.bStable = Earlier != nullptr && Earlier->Equals(Size, 0.5);
			FGraphNodeGeometrySnapshot TrueSnapshot;
			TrueSnapshot.NodeGuid = Node->NodeGuid;
			TrueSnapshot.PersistedPosition = Position;
			TrueSnapshot.Position = Position;
			TrueSnapshot.Bounds = FSlateRect::FromPointAndExtent(Position, Size);
			TrueSnapshot.SizeSource = EGraphNodeSizeSource::SlateGeometry;
			TruthGeometry.Nodes.Add(Node, TrueSnapshot);
			for (UEdGraphPin* Pin : Node->Pins)
			{
				const TSharedPtr<SGraphPin> PinWidget = Pin != nullptr ? Widget->FindWidgetForPin(Pin) : nullptr;
				if (!PinWidget.IsValid() || !PinWidget->GetVisibility().IsVisible()) { continue; }
				const float HorizontalCoordinate = Pin->Direction == EGPD_Input ? 0.0f : 1.0f;
				const FVector2f Anchor = PinWidget->GetTickSpaceGeometry().GetAbsolutePositionAtCoordinates(
					FVector2f{ HorizontalCoordinate, 0.5f }
				);
				const FVector2D Offset(NodeGeometry.AbsoluteToLocal(Anchor));
				Entry.PinOffsets.Add(Pin->PinName, Offset);
				FGraphPinGeometrySnapshot PinSnapshot;
				PinSnapshot.PinId = Pin->PinId;
				PinSnapshot.NodeGuid = Node->NodeGuid;
				PinSnapshot.NodeOffset = Offset;
				PinSnapshot.Anchor = Position + Offset;
				TruthGeometry.Pins.Add(Pin, PinSnapshot);
			}
		}
	}

	[[nodiscard]]
	FLayoutDefects MeasureAgainstTruth(const UEdGraph& Formatted, const FGraphGeometrySnapshot* Believed) const
	{
		TMap<FName, const UEdGraphNode*> SourceByName;
		for (const UEdGraphNode* Node : Nodes)
		{
			SourceByName.Add(Node->GetFName(), Node);
		}
		struct FBoxedNode
		{
			const UEdGraphNode* Node = nullptr;
			const FTrueNode* True = nullptr;
			FBox2D TrueBox;
			FBox2D BelievedBox;
		};
		TArray<FBoxedNode> Boxed;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Formatted.Nodes)
		{
			const UEdGraphNode* Node = Pointer.Get();
			if (!IsMeasured(Node) || Node->IsA<UK2Node_Knot>()) { continue; }
			const UEdGraphNode* const* Source = SourceByName.Find(Node->GetFName());
			const FTrueNode* True = Source != nullptr ? Truth.Find(*Source) : nullptr;
			if (True == nullptr) { continue; }
			const FVector2D Position(Node->NodePosX, Node->NodePosY);
			FVector2D BelievedSize = PersistedOrFallbackSize(**Source);
			if (Believed != nullptr)
			{
				if (const FGraphNodeGeometrySnapshot* Snapshot = Believed->FindNode(*Source);
					Snapshot != nullptr && Snapshot->Bounds.IsSet())
				{
					BelievedSize = BoundsSize(Snapshot->Bounds.GetValue());
				}
			}
			Boxed.Add({ Node, True, FBox2D(Position, Position + True->Size), FBox2D(Position, Position + BelievedSize) });
		}
		const auto Overlap = [](const FBox2D& A, const FBox2D& B)
		{
			return A.Min.X < B.Max.X - 1.0 && B.Min.X < A.Max.X - 1.0 && A.Min.Y < B.Max.Y - 1.0 && B.Min.Y < A.Max.Y - 1.0;
		};
		const auto TightGap = [](const FBox2D& A, const FBox2D& B)
		{
			const bool bShareRows = A.Min.Y < B.Max.Y - 1.0 && B.Min.Y < A.Max.Y - 1.0;
			const double Gap = FMath::Max(B.Min.X - A.Max.X, A.Min.X - B.Max.X);
			return bShareRows && Gap > -1.0 && Gap < LayoutCell - 1.0;
		};
		FLayoutDefects Defects;
		for (int32 First = 0; First < Boxed.Num(); ++First)
		{
			for (int32 Second = First + 1; Second < Boxed.Num(); ++Second)
			{
				if (TightGap(Boxed[First].TrueBox, Boxed[Second].TrueBox))
				{
					++Defects.TightGaps;
					Defects.HiddenTightGaps += TightGap(Boxed[First].BelievedBox, Boxed[Second].BelievedBox) ? 0 : 1;
				}
				if (!Overlap(Boxed[First].TrueBox, Boxed[Second].TrueBox)) { continue; }
				++Defects.Overlaps;
				Defects.HiddenOverlaps += Overlap(Boxed[First].BelievedBox, Boxed[Second].BelievedBox) ? 0 : 1;
			}
		}
		TMap<const UEdGraphNode*, const FBoxedNode*> ByNode;
		for (const FBoxedNode& Entry : Boxed)
		{
			ByNode.Add(Entry.Node, &Entry);
		}
		for (const FBoxedNode& Source : Boxed)
		{
			for (const UEdGraphPin* Pin : Source.Node->Pins)
			{
				if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
				const FVector2D* OutputOffset = Source.True->PinOffsets.Find(Pin->PinName);
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
				{
					const FBoxedNode* const* Target = Linked != nullptr ? ByNode.Find(Linked->GetOwningNodeUnchecked())
																		: nullptr;
					const FVector2D* InputOffset = Target != nullptr ? (*Target)->True->PinOffsets.Find(Linked->PinName)
																	 : nullptr;
					if (OutputOffset == nullptr || InputOffset == nullptr) { continue; }
					const FVector2D Start = Source.TrueBox.Min + *OutputOffset;
					const FVector2D End = (*Target)->TrueBox.Min + *InputOffset;
					for (const FBoxedNode& Obstacle : Boxed)
					{
						if (&Obstacle == &Source || &Obstacle == *Target) { continue; }
						const FBox2D Interior(Obstacle.TrueBox.Min + FVector2D(1.0), Obstacle.TrueBox.Max - FVector2D(1.0));
						if (FMath::LineBoxIntersection(
								FBox(FVector(Interior.Min, -1.0), FVector(Interior.Max, 1.0)),
								FVector(Start, 0.0),
								FVector(End, 0.0),
								FVector(End - Start, 0.0)
							))
						{
							++Defects.WiresUnderNodes;
						}
					}
				}
			}
		}
		return Defects;
	}

	[[nodiscard]]
	UEdGraph* DuplicateWorkingGraph(const TCHAR* Suffix)
	{
		UBlueprint* Copy = DuplicateBlueprintKeepingName(*Working.Get(), *FString::Printf(TEXT("SizeProbe_%s"), Suffix));
		if (Copy == nullptr) { return nullptr; }
		Copies.Emplace(Copy);
		return FindGraph(*Copy, Graph->GetFName());
	}

	[[nodiscard]]
	TSet<UEdGraphNode*> ScopeOf(UEdGraph& Target) const
	{
		TSet<UEdGraphNode*> Scope;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Target.Nodes)
		{
			if (UEdGraphNode* Node = Pointer.Get(); Node != nullptr && Node->IsA<UK2Node>()) { Scope.Add(Node); }
		}
		return Scope;
	}

	void FormatAndReport(
		FAutomationTestBase& Test, const TCHAR* Name, const FGraphGeometrySnapshot* Geometry, TSharedRef<FJsonObject> Report
	)
	{
		UEdGraph* Copy = DuplicateWorkingGraph(Name);
		if (Copy == nullptr)
		{
			Test.AddError(FString::Printf(TEXT("%s: could not duplicate the graph for %s."), *Label, Name));
			return;
		}
		FGraphGeometrySnapshot Remapped;
		Remapped.Status = EGraphGeometrySnapshotStatus::Ready;
		if (Geometry != nullptr) { Remapped = Geometry->RemapToGraph(*Graph, *Copy); }
		const FLayoutDefects Before = MeasureAgainstTruth(*Copy, Geometry);
		const FK2FormatResult Result = FK2GraphFormatter::Format(*Copy, Remapped, ScopeOf(*Copy), false, *Settings);
		const FLayoutDefects After = MeasureAgainstTruth(*Copy, Geometry);
		FGraphGeometrySnapshot SecondGeometry;
		SecondGeometry.Status = EGraphGeometrySnapshotStatus::Ready;
		if (Geometry != nullptr) { SecondGeometry = Geometry->RemapToGraph(*Graph, *Copy); }
		const FK2FormatResult Second = FK2GraphFormatter::Format(*Copy, SecondGeometry, ScopeOf(*Copy), false, *Settings);
		Test.AddInfo(
			FString::Printf(
				TEXT(
					"%s formatted with %s sizes: status %d moved %d; against true sizes overlaps %d->%d (hidden from "
					"the formatter %d), sub-cell gaps %d->%d (hidden %d), straight wires under nodes %d->%d; second "
					"pass with the same sizes moved %d"
				),
				*Label,
				Name,
				static_cast<int32>(Result.Status),
				Result.MovedNodeCount,
				Before.Overlaps,
				After.Overlaps,
				After.HiddenOverlaps,
				Before.TightGaps,
				After.TightGaps,
				After.HiddenTightGaps,
				Before.WiresUnderNodes,
				After.WiresUnderNodes,
				Second.MovedNodeCount
			)
		);
		const TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetNumberField(TEXT("status"), static_cast<int32>(Result.Status));
		Entry->SetNumberField(TEXT("moved"), Result.MovedNodeCount);
		Entry->SetNumberField(TEXT("overlaps_before"), Before.Overlaps);
		Entry->SetNumberField(TEXT("overlaps_after"), After.Overlaps);
		Entry->SetNumberField(TEXT("hidden_overlaps_after"), After.HiddenOverlaps);
		Entry->SetNumberField(TEXT("wires_under_nodes_before"), Before.WiresUnderNodes);
		Entry->SetNumberField(TEXT("wires_under_nodes_after"), After.WiresUnderNodes);
		Entry->SetNumberField(TEXT("tight_gaps_before"), Before.TightGaps);
		Entry->SetNumberField(TEXT("tight_gaps_after"), After.TightGaps);
		Entry->SetNumberField(TEXT("hidden_tight_gaps_after"), After.HiddenTightGaps);
		Entry->SetNumberField(TEXT("second_pass_moved"), Second.MovedNodeCount);
		Report->SetObjectField(FString::Printf(TEXT("format_%s"), Name), Entry);
	}

	void Finish(FAutomationTestBase& Test)
	{
		int32 Unmeasured = 0;
		int32 Unstable = 0;
		TMap<FString, int32> FitMismatchBySource;
		TMap<FString, int32> FitCountBySource;
		int32 PersistedMismatch = 0;
		double FitMaxWidthError = 0.0;
		double FitMaxHeightError = 0.0;
		double PersistedMaxWidthError = 0.0;
		double PersistedMaxHeightError = 0.0;
		TArray<FString> Samples;
		TArray<TSharedPtr<FJsonValue>> NodeRows;
		for (UEdGraphNode* Node : Nodes)
		{
			const FTrueNode* True = Truth.Find(Node);
			if (True == nullptr)
			{
				++Unmeasured;
				Test.AddInfo(
					FString::Printf(
						TEXT("%s: '%s' (%s) at (%d,%d) was never fully inside a 1:1 view"),
						*Label,
						*Node->GetName(),
						*Node->GetClass()->GetName(),
						Node->NodePosX,
						Node->NodePosY
					)
				);
				continue;
			}
			Unstable += True->bStable ? 0 : 1;
			const FGraphNodeGeometrySnapshot* Fit = FitGeometry.FindNode(Node);
			const FVector2D FitSize = Fit != nullptr && Fit->Bounds.IsSet() ? BoundsSize(Fit->Bounds.GetValue())
																			: FVector2D::ZeroVector;
			const FString Source = Fit != nullptr ? SizeSourceName(Fit->SizeSource) : TEXT("missing");
			++FitCountBySource.FindOrAdd(Source);
			const FVector2D FitError = FitSize - True->Size;
			const FVector2D PersistedError = PersistedOrFallbackSize(*Node) - True->Size;
			FitMaxWidthError = FMath::Max(FitMaxWidthError, FMath::Abs(FitError.X));
			FitMaxHeightError = FMath::Max(FitMaxHeightError, FMath::Abs(FitError.Y));
			PersistedMaxWidthError = FMath::Max(PersistedMaxWidthError, FMath::Abs(PersistedError.X));
			PersistedMaxHeightError = FMath::Max(PersistedMaxHeightError, FMath::Abs(PersistedError.Y));
			const bool bFitMismatch = FMath::Abs(FitError.X) > SizeTolerance || FMath::Abs(FitError.Y) > SizeTolerance;
			FitMismatchBySource.FindOrAdd(Source) += bFitMismatch ? 1 : 0;
			PersistedMismatch +=
				FMath::Abs(PersistedError.X) > SizeTolerance || FMath::Abs(PersistedError.Y) > SizeTolerance ? 1 : 0;
			if (bFitMismatch && Samples.Num() < 8)
			{
				Samples.Add(
					FString::Printf(
						TEXT("%s true %.0fx%.0f fit %.0fx%.0f (%s) persisted %dx%d"),
						*Node->GetName(),
						True->Size.X,
						True->Size.Y,
						FitSize.X,
						FitSize.Y,
						*Source,
						Node->NodeWidth,
						Node->NodeHeight
					)
				);
			}
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("node"), Node->GetName());
			Row->SetStringField(TEXT("class"), Node->GetClass()->GetName());
			Row->SetNumberField(TEXT("true_w"), True->Size.X);
			Row->SetNumberField(TEXT("true_h"), True->Size.Y);
			Row->SetNumberField(TEXT("fit_w"), FitSize.X);
			Row->SetNumberField(TEXT("fit_h"), FitSize.Y);
			Row->SetStringField(TEXT("fit_source"), Source);
			Row->SetNumberField(TEXT("persisted_w"), Node->NodeWidth);
			Row->SetNumberField(TEXT("persisted_h"), Node->NodeHeight);
			Row->SetBoolField(TEXT("stable"), True->bStable);
			NodeRows.Add(MakeShared<FJsonValueObject>(Row));
		}

		TArray<FString> SourceText;
		for (const TPair<FString, int32>& Count : FitCountBySource)
		{
			SourceText.Add(
				FString::Printf(TEXT("%s %d (%d wrong)"), *Count.Key, Count.Value, FitMismatchBySource.FindRef(Count.Key))
			);
		}
		Test.AddInfo(
			FString::Printf(
				TEXT(
					"%s: %d nodes, %d measured at 1:1 (zoom %.2f LOD %d), %d unstable. Zoom-to-fit was zoom %.3f LOD "
					"%d; "
					"its sizes by source: %s; max error %.0fx%.0f. Persisted/fallback sizes wrong for %d nodes, max "
					"error %.0fx%.0f. Samples: %s"
				),
				*Label,
				Nodes.Num(),
				Truth.Num(),
				TruthZoom,
				TruthLod,
				Unstable,
				FitZoom,
				FitLod,
				*FString::Join(SourceText, TEXT(", ")),
				FitMaxWidthError,
				FitMaxHeightError,
				PersistedMismatch,
				PersistedMaxWidthError,
				PersistedMaxHeightError,
				*FString::Join(Samples, TEXT("; "))
			)
		);
		Test.TestEqual(*FString::Printf(TEXT("%s: every node is measured at 1:1"), *Label), Unmeasured, 0);
		int32 FitWrong = 0;
		for (const TPair<FString, int32>& Count : FitMismatchBySource)
		{
			FitWrong += Count.Value;
		}
		Test.TestEqual(
			*FString::Printf(TEXT("%s: given a zoomed-out graph when captured then every node size matches 1:1"), *Label),
			FitWrong,
			0
		);

		const TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
		Report->SetStringField(TEXT("graph"), Label);
		Report->SetNumberField(TEXT("fit_zoom"), FitZoom);
		Report->SetNumberField(TEXT("fit_lod"), FitLod);
		Report->SetNumberField(TEXT("truth_zoom"), TruthZoom);
		Report->SetNumberField(TEXT("truth_lod"), TruthLod);
		Report->SetArrayField(TEXT("nodes"), NodeRows);

		MeasureStandaloneWidgets(Test, Report);
		TruthGeometry.Status = EGraphGeometrySnapshotStatus::Ready;
		FormatAndReport(Test, TEXT("standalone"), &StandaloneGeometry, Report);
		FormatAndReport(Test, TEXT("fit"), &FitGeometry, Report);
		FormatAndReport(Test, TEXT("true"), &TruthGeometry, Report);
		FormatAndReport(Test, TEXT("headless"), nullptr, Report);

		FString Json;
		const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
		FJsonSerializer::Serialize(Report, Writer);
		const FString Directory = FPaths::ProjectSavedDir() / TEXT("GraphScorecard/node_size_probe");
		IFileManager::Get().MakeDirectory(*Directory, true);
		FFileHelper::SaveStringToFile(Json, *(Directory / (Label.Replace(TEXT("."), TEXT("_")) + TEXT(".json"))));
	}

	/**
	 * A node widget outside any panel reports DefaultDetail LOD, so its prepassed desired size is
	 * the 1:1 size regardless of the user's zoom or whether the node is on screen.
	 */
	void MeasureStandaloneWidgets(FAutomationTestBase& Test, TSharedRef<FJsonObject> Report)
	{
		StandaloneGeometry = FitGeometry;
		int32 Compared = 0;
		int32 Wrong = 0;
		double MaxWidthError = 0.0;
		double MaxHeightError = 0.0;
		TArray<FString> Samples;
		for (UEdGraphNode* Node : Nodes)
		{
			const TSharedPtr<SGraphNode> Widget = FNodeFactory::CreateNodeWidget(Node);
			if (!Widget.IsValid()) { continue; }
			Widget->SlatePrepass(1.0f);
			const FVector2D Size(Widget->GetDesiredSize());
			if (FGraphNodeGeometrySnapshot* Snapshot = StandaloneGeometry.Nodes.Find(Node))
			{
				const FVector2D TopLeft(Node->NodePosX, Node->NodePosY);
				Snapshot->Bounds = FSlateRect::FromPointAndExtent(TopLeft, Size);
			}
			const FTrueNode* True = Truth.Find(Node);
			if (True == nullptr) { continue; }
			++Compared;
			const FVector2D Error = Size - True->Size;
			MaxWidthError = FMath::Max(MaxWidthError, FMath::Abs(Error.X));
			MaxHeightError = FMath::Max(MaxHeightError, FMath::Abs(Error.Y));
			if (FMath::Abs(Error.X) > SizeTolerance || FMath::Abs(Error.Y) > SizeTolerance)
			{
				++Wrong;
				if (Samples.Num() < 6)
				{
					Samples.Add(
						FString::Printf(
							TEXT("%s true %.0fx%.0f standalone %.0fx%.0f"),
							*Node->GetName(),
							True->Size.X,
							True->Size.Y,
							Size.X,
							Size.Y
						)
					);
				}
			}
		}
		Test.AddInfo(
			FString::Printf(
				TEXT("%s: standalone 1:1 widget sizes wrong for %d of %d nodes, max error %.0fx%.0f. Samples: %s"),
				*Label,
				Wrong,
				Compared,
				MaxWidthError,
				MaxHeightError,
				*FString::Join(Samples, TEXT("; "))
			)
		);
		Report->SetNumberField(TEXT("standalone_wrong"), Wrong);
		Report->SetNumberField(TEXT("standalone_compared"), Compared);
	}

	void CloseWindow()
	{
		if (Window.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().DestroyWindowImmediately(Window.ToSharedRef());
		}
		Editor.Reset();
		Window.Reset();
	}

	TStrongObjectPtr<UBlueprint> Working;
	TStrongObjectPtr<UFormatterSettings> Settings;
	TArray<TStrongObjectPtr<UBlueprint>> Copies;
	UEdGraph* Graph = nullptr;
	FString Label;
	TArray<UEdGraphNode*> Nodes;
	TArray<FVector2D> Views;
	TMap<UEdGraphNode*, FTrueNode> Truth;
	FGraphGeometrySnapshot TruthGeometry;
	FGraphGeometrySnapshot FitGeometry;
	FGraphGeometrySnapshot StandaloneGeometry;
	TMap<const UEdGraphNode*, FVector2D> FirstPassSizes;
	TSharedPtr<SGraphEditor> Editor;
	TSharedPtr<SWindow> Window;
	EStage Stage = EStage::ZoomToFit;
	int32 StageTicks = 0;
	int32 TotalTicks = 0;
	int32 ViewIndex = 0;
	float FitZoom = 0.0f;
	int32 FitLod = 0;
	float TruthZoom = 0.0f;
	int32 TruthLod = 0;
};

DEFINE_LATENT_AUTOMATION_COMMAND_TWO_PARAMETER(
	FNodeSizeProbeCommand, TSharedPtr<FNodeSizeProbe>, Probe, FAutomationTestBase*, Test
);

bool FNodeSizeProbeCommand::Update() { return Probe.IsValid() && Test != nullptr ? Probe->Update(*Test) : true; }

bool StartProbe(FAutomationTestBase& Test, const TCHAR* AssetPath, const FName GraphName)
{
	UBlueprint* Source = LoadObject<UBlueprint>(nullptr, AssetPath);
	if (!Test.TestNotNull(TEXT("loads the probe Blueprint"), Source)) { return false; }
	UBlueprint* Working = DuplicateBlueprintKeepingName(*Source, TEXT("SizeProbe"));
	if (!Test.TestNotNull(TEXT("creates a transient copy"), Working)) { return false; }
	UEdGraph* Graph = FindGraph(*Working, GraphName);
	if (!Test.TestNotNull(TEXT("finds the probe graph"), Graph)) { return false; }
	UFormatterSettings* Settings = NewObject<UFormatterSettings>(GetTransientPackage());
	Settings->bEnableK2Formatter = true;
	Settings->bUseProjectFormattingStyle = true;
	const TSharedPtr<FNodeSizeProbe> Probe = MakeShared<FNodeSizeProbe>(
		*Working, *Graph, *Settings, FString::Printf(TEXT("%s.%s"), *Source->GetName(), *GraphName.ToString())
	);
	if (!Probe->Open(Test)) { return false; }
	ADD_LATENT_AUTOMATION_COMMAND(FNodeSizeProbeCommand(Probe, &Test));
	return true;
}
} // namespace NodeSizeAccuracyPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2NodeSizeAccuracyDuplicateTest,
	"Project.Unit Tests.GraphFormatter.K2.NodeSizeAccuracy.GivenATransientCopyThenNodesMeasureAsInTheSource",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter
)

bool FK2NodeSizeAccuracyDuplicateTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	UBlueprint* Source =
		LoadObject<UBlueprint>(nullptr, TEXT("/Game/Player/HeldObject/BPC_ResourceCarrier.BPC_ResourceCarrier"));
	if (!TestNotNull(TEXT("loads BPC_ResourceCarrier"), Source)) { return false; }
	UPackage* SourcePackage = Source->GetOutermost();
	const bool bWasDirty = SourcePackage != nullptr && SourcePackage->IsDirty();
	UEdGraph* SourceGraph = NodeSizeAccuracyPrivate::FindGraph(*Source, TEXT("DetachActor"));
	if (!TestNotNull(TEXT("finds DetachActor"), SourceGraph)) { return false; }
	const TStrongObjectPtr<UBlueprint> Copy(DuplicateBlueprintKeepingName(*Source, TEXT("SizeCopy")));
	UEdGraph* CopyGraph = Copy.IsValid() ? NodeSizeAccuracyPrivate::FindGraph(*Copy, TEXT("DetachActor")) : nullptr;
	if (!TestNotNull(TEXT("finds the copy's DetachActor"), CopyGraph)) { return false; }

	const FGraphGeometrySnapshot SourceSizes = FGraphGeometrySnapshot::CaptureDetached(*SourceGraph);
	const FGraphGeometrySnapshot CopySizes = FGraphGeometrySnapshot::CaptureDetached(*CopyGraph);
	TMap<FName, FVector2D> SourceByName;
	TMap<FName, FString> SourceTitles;
	for (const TObjectPtr<UEdGraphNode>& Node : SourceGraph->Nodes)
	{
		if (Node != nullptr)
		{
			SourceTitles.Add(Node->GetFName(), Node->GetNodeTitle(ENodeTitleType::FullTitle).ToString());
		}
	}
	for (const TPair<const UEdGraphNode*, FGraphNodeGeometrySnapshot>& Pair : SourceSizes.Nodes)
	{
		if (Pair.Value.Bounds.IsSet())
		{
			SourceByName.Add(Pair.Key->GetFName(), NodeSizeAccuracyPrivate::BoundsSize(*Pair.Value.Bounds));
		}
	}
	int32 Different = 0;
	for (const TPair<const UEdGraphNode*, FGraphNodeGeometrySnapshot>& Pair : CopySizes.Nodes)
	{
		const FVector2D* InSource = SourceByName.Find(Pair.Key->GetFName());
		if (InSource == nullptr || !Pair.Value.Bounds.IsSet()) { continue; }
		const FVector2D InCopy = NodeSizeAccuracyPrivate::BoundsSize(*Pair.Value.Bounds);
		AddInfo(
			FString::Printf(
				TEXT("%s source title [%s] copy title [%s]: source %.0fx%.0f, copy %.0fx%.0f"),
				*Pair.Key->GetName(),
				*SourceTitles.FindRef(Pair.Key->GetFName()).Replace(TEXT("\n"), TEXT(" / ")),
				*Pair.Key->GetNodeTitle(ENodeTitleType::FullTitle).ToString().Replace(TEXT("\n"), TEXT(" / ")),
				InSource->X,
				InSource->Y,
				InCopy.X,
				InCopy.Y
			)
		);
		Different += InSource->Equals(InCopy, 1.0) ? 0 : 1;
	}
	TestEqual(TEXT("given a transient copy when measured then every node has its source size"), Different, 0);
	TestEqual(TEXT("measuring the source leaves its package dirty state alone"), SourcePackage->IsDirty(), bWasDirty);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2NodeSizeAccuracyLoomLiftCatWalkTest,
	"Project.Unit Tests.GraphFormatter.K2.LiveSlate.NodeSizeAccuracy.LoomLiftCatWalkEventGraph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter
)

bool FK2NodeSizeAccuracyLoomLiftCatWalkTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	return NodeSizeAccuracyPrivate::StartProbe(
		*this, TEXT("/Game/Development/LoomCradle/Blueprints/BP_LoomLiftCatWalk.BP_LoomLiftCatWalk"), TEXT("EventGraph")
	);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FK2NodeSizeAccuracyResourceCarrierTest,
	"Project.Unit Tests.GraphFormatter.K2.LiveSlate.NodeSizeAccuracy.ResourceCarrierEventGraph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter
)

bool FK2NodeSizeAccuracyResourceCarrierTest::RunTest(const FString& Parameters)
{
	(void)Parameters;
	return NodeSizeAccuracyPrivate::StartProbe(
		*this, TEXT("/Game/Player/HeldObject/BPC_ResourceCarrier.BPC_ResourceCarrier"), TEXT("EventGraph")
	);
}
} // namespace GraphFormatter::K2::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
