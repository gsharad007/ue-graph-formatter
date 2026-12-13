/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "Benchmark/SGraphFormatterBenchmark.h"

#include "Benchmark/GraphFormatterBenchmark.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditor.h"
#include "HAL/FileManager.h"
#include "ImageUtils.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "SGraphPanel.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SUniformGridPanel.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace GraphFormatter::Benchmark
{
namespace BenchmarkWidgetPrivate
{
struct FCriterionDefinition
{
	const TCHAR* Key;
	const TCHAR* Label;
	const TCHAR* ToolTip;
};

const FCriterionDefinition Criteria[] = {
	{ TEXT("overall_readability"),
     TEXT("Overall readability"),
     TEXT("Which result looks most like a careful human laid it out?")                                     },
	{ TEXT("execution_flow"),
     TEXT("Execution flow"),
     TEXT("Prefer straight, left-to-right execution spines and clear branch lanes.")                       },
	{ TEXT("data_grouping"),
     TEXT("Input grouping"),
     TEXT("Prefer pure/data providers grouped closely and legibly around their consumers.")                },
	{ TEXT("wire_routing"),
     TEXT("Wire routing"),
     TEXT("Prefer fewer crossings, fewer wires under nodes, and useful reroutes rather than clutter.")     },
	{ TEXT("authored_intent"),
     TEXT("Preserves intent"),
     TEXT("Prefer a result that improves defects without needlessly destroying the authored composition.") },
};

constexpr const TCHAR* AllCandidatesChoice = TEXT("All");

[[nodiscard]]
TValueOrError<FIntPoint, FString> SaveWidgetPng(const TSharedRef<SWidget>& Widget, const FString& Filename)
{
	TArray<FColor> Pixels;
	FIntVector ImageSize;
	if (!FSlateApplication::Get().TakeScreenshot(Widget, Pixels, ImageSize))
	{
		return MakeError(FString::Printf(TEXT("Could not capture '%s' from Slate."), *Filename));
	}
	TArray64<uint8> Compressed;
	FImageUtils::PNGCompressImageArray(
		ImageSize.X, ImageSize.Y, TArrayView64<const FColor>(Pixels.GetData(), Pixels.Num()), Compressed
	);
	if (!FFileHelper::SaveArrayToFile(Compressed, *Filename))
	{
		return MakeError(FString::Printf(TEXT("Could not write screenshot '%s'."), *Filename));
	}
	return MakeValue(FIntPoint(ImageSize.X, ImageSize.Y));
}

[[nodiscard]]
FVector2D NodeDrawSize(const UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry)
{
	if (const K2::FGraphNodeGeometrySnapshot* NodeGeometry = Geometry.FindNode(&Node))
	{
		if (NodeGeometry->Bounds.IsSet())
		{
			const FSlateRect& Bounds = NodeGeometry->Bounds.GetValue();
			return FVector2D(Bounds.Right - Bounds.Left, Bounds.Bottom - Bounds.Top);
		}
	}
	return FVector2D(
		Node.NodeWidth > 0 ? static_cast<double>(Node.NodeWidth) : 160.0,
		Node.NodeHeight > 0 ? static_cast<double>(Node.NodeHeight) : 80.0
	);
}

[[nodiscard]]
TOptional<FBox2D> FindContentBounds(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry)
{
	FBox2D Bounds(EForceInit::ForceInit);
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr) { continue; }
		const FVector2D Position(Node->NodePosX, Node->NodePosY);
		Bounds += Position;
		Bounds += Position + NodeDrawSize(*Node, Geometry);
	}
	if (!Bounds.bIsValid) { return {}; }
	return Bounds;
}

[[nodiscard]]
const UEdGraph* PaneGraph(const FGraphFormatterBenchmarkRun& Run, const int32 PaneIndex)
{ return PaneIndex == 0 ? Run.OriginalGraph : Run.Candidates[PaneIndex - 1].Graph; }

[[nodiscard]]
const K2::FGraphGeometrySnapshot& PaneGeometry(const FGraphFormatterBenchmarkRun& Run, const int32 PaneIndex)
{ return PaneIndex == 0 ? Run.OriginalGeometry : Run.Candidates[PaneIndex - 1].Geometry; }

[[nodiscard]]
FVector2D PaneViewportSize(const SGraphPanel& Panel)
{ return FVector2D(Panel.GetTickSpaceGeometry().GetLocalSize()); }

struct FPaneExtents
{
	TArray<FBox2D> ContentBounds;
	FVector2D LargestContent = FVector2D(1.0, 1.0);
	FVector2D SmallestViewport = FVector2D(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
};

[[nodiscard]]
TValueOrError<FPaneExtents, FString> MeasurePanes(
	const FGraphFormatterBenchmarkRun& Run, const TConstArrayView<TSharedPtr<SGraphEditor>> GraphEditors
)
{
	FPaneExtents Extents;
	Extents.ContentBounds.Reserve(GraphEditors.Num());
	for (int32 Index = 0; Index < GraphEditors.Num(); ++Index)
	{
		const UEdGraph* Graph = PaneGraph(Run, Index);
		const TOptional<FBox2D> Bounds = Graph != nullptr ? FindContentBounds(*Graph, PaneGeometry(Run, Index))
														  : TOptional<FBox2D>();
		if (!Bounds.IsSet())
		{
			return MakeError(FString::Printf(TEXT("Benchmark pane %d has no measurable graph content."), Index + 1));
		}
		Extents.ContentBounds.Add(Bounds.GetValue());
		Extents.LargestContent = Extents.LargestContent.ComponentMax(Bounds->GetSize());
		const SGraphPanel* Panel = GraphEditors[Index].IsValid() ? GraphEditors[Index]->GetGraphPanel() : nullptr;
		if (Panel == nullptr)
		{
			return MakeError(FString::Printf(TEXT("Benchmark pane %d has no graph panel."), Index + 1));
		}
		Extents.SmallestViewport = Extents.SmallestViewport.ComponentMin(PaneViewportSize(*Panel));
	}
	return MakeValue(MoveTemp(Extents));
}

[[nodiscard]]
float CommonZoomFor(const FPaneExtents& Extents)
{
	constexpr double GraphPadding = 128.0;
	constexpr double ViewportPadding = 32.0;
	const double AvailableWidth = FMath::Max(1.0, Extents.SmallestViewport.X - ViewportPadding * 2.0);
	const double AvailableHeight = FMath::Max(1.0, Extents.SmallestViewport.Y - ViewportPadding * 2.0);
	const double WidthZoom = AvailableWidth / (Extents.LargestContent.X + GraphPadding * 2.0);
	const double HeightZoom = AvailableHeight / (Extents.LargestContent.Y + GraphPadding * 2.0);
	return static_cast<float>(FMath::Clamp(FMath::Min(WidthZoom, HeightZoom), 0.05, 1.0));
}

void CenterPane(SGraphEditor& Editor, const FBox2D& ContentBounds, const float Zoom)
{
	const FVector2D ViewportSize = PaneViewportSize(*Editor.GetGraphPanel());
	const FVector2D Center = ContentBounds.GetCenter();
	Editor.SetViewLocation(FVector2f(Center - ViewportSize / (2.0 * Zoom)), Zoom);
	FVector2f IgnoredLocation;
	float ActualZoom = Zoom;
	Editor.GetViewLocation(IgnoredLocation, ActualZoom);
	Editor.SetViewLocation(FVector2f(Center - ViewportSize / (2.0 * FMath::Max(ActualZoom, 0.01f))), ActualZoom);
}

[[nodiscard]]
TArray<FString> CapturePanes(FGraphFormatterBenchmarkRun& Run, const TConstArrayView<TSharedPtr<SGraphEditor>> GraphEditors)
{
	TArray<FString> Errors;
	const auto CapturePane = [&Run, &Errors](const TSharedPtr<SGraphEditor>& Editor, const FString& Filename, FIntPoint& Size)
	{
		TValueOrError<FIntPoint, FString> Saved =
			SaveWidgetPng(Editor.ToSharedRef(), FPaths::Combine(Run.ReportDirectory, Filename));
		if (Saved.HasError())
		{
			Errors.Add(Saved.StealError());
			return;
		}
		Size = Saved.GetValue();
	};
	Run.OriginalScreenshotFilename = TEXT("original.png");
	CapturePane(GraphEditors[0], Run.OriginalScreenshotFilename, Run.OriginalScreenshotSize);
	for (int32 Index = 0; Index < Run.Candidates.Num(); ++Index)
	{
		FBenchmarkCandidate& Candidate = Run.Candidates[Index];
		Candidate.ScreenshotFilename = FString::Printf(TEXT("candidate_%s.png"), *Candidate.BlindLabel);
		CapturePane(GraphEditors[Index + 1], Candidate.ScreenshotFilename, Candidate.ScreenshotSize);
	}
	return Errors;
}

[[nodiscard]]
FText FormatMetrics(const FGraphQualityMetrics& Metrics)
{
	return FText::FromString(
		FString::Printf(
			TEXT(
				"Penalty %.0f  |  overlaps %d  |  wire/node hits %d  |  crossings E%d/D%d  |  exec bends %d (dY %.0f)  "
				"|  grid X%d/Y%d  |  semantic moved %d (sum %.0f)  |  knots %d (+%d), moved %d (sum %.0f)"
			),
			Metrics.CompositePenalty,
			Metrics.NodeOverlapCount,
			Metrics.WireThroughNodeCount,
			Metrics.ExecutionCrossingCount,
			Metrics.DataCrossingCount,
			Metrics.NonStraightPrimaryExecutionEdgeCount,
			Metrics.PrimaryExecutionVerticalError,
			Metrics.OffGridXCount,
			Metrics.OffGridYCount,
			Metrics.MovedSemanticNodeCount,
			Metrics.TotalNodeMovement,
			Metrics.RerouteNodeCount,
			Metrics.AddedRerouteNodeCount,
			Metrics.MovedRerouteNodeCount,
			Metrics.TotalRerouteNodeMovement
		)
	);
}
} // namespace BenchmarkWidgetPrivate

using namespace BenchmarkWidgetPrivate;

void SGraphFormatterBenchmark::Construct(const FArguments& Arguments)
{
	Run = Arguments._Run;
	if (!Run.IsValid())
	{
		ChildSlot[SNew(STextBlock).Text(FText::FromString(TEXT("The comparison run is unavailable.")))];
		return;
	}

	ChildSlot[SNew(SBorder)
				  .BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
				  .Padding(
					  8.0f
				  )[SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(
						4.0f
					)[SNew(STextBlock)
						  .Text(
							  FText::FromString(
								  FString::Printf(
									  TEXT("Original reference plus %d randomized candidates for %s :: %s. Source asset remains untouched."),
									  Run->Candidates.Num(),
									  *Run->SourceAssetPath,
									  *Run->SourceGraphName
								  )
							  )
						  )
						  .Font(FAppStyle::GetFontStyle(TEXT("HeadingExtraSmall")))]
					+ SVerticalBox::Slot().FillHeight(1.0f).Padding(2.0f)[MakeGraphGrid()]
					+ SVerticalBox::Slot().AutoHeight().Padding(4.0f)[MakeBallot()]]];
}

TSharedRef<SWidget> SGraphFormatterBenchmark::MakeGraphGrid()
{
	constexpr int32 ColumnCount = 3;
	const int32 PaneCount = Run->Candidates.Num() + 1;
	const int32 RowCount = FMath::DivideAndRoundUp(PaneCount, ColumnCount);
	const TSharedRef<SGridPanel> Grid = SNew(SGridPanel);
	for (int32 Column = 0; Column < ColumnCount; ++Column)
	{
		Grid->SetColumnFill(Column, 1.0f);
	}
	for (int32 Row = 0; Row < RowCount; ++Row)
	{
		Grid->SetRowFill(Row, 1.0f);
	}
	for (int32 Pane = 0; Pane < PaneCount; ++Pane)
	{
		const int32 CandidateIndex = Pane == 0 ? INDEX_NONE : Pane - 1;
		Grid->AddSlot(Pane % ColumnCount, Pane / ColumnCount).Padding(3.0f)[MakeGraphPane(CandidateIndex)];
	}
	return Grid;
}

TSharedRef<SWidget> SGraphFormatterBenchmark::MakeGraphPane(const int32 CandidateIndex)
{
	UEdGraph* Graph = CandidateIndex == INDEX_NONE
						? Run->OriginalGraph
						: (Run->Candidates.IsValidIndex(CandidateIndex) ? Run->Candidates[CandidateIndex].Graph : nullptr);
	SGraphEditor::FGraphEditorEvents Events;
	TSharedPtr<SGraphEditor> GraphEditor;
	if (Graph != nullptr)
	{
		GraphEditor = SNew(SGraphEditor)
						  .IsEditable(false)
						  .DisplayAsReadOnly(false)
						  .ShowGraphStateOverlay(false)
						  .AllowConnectionSlicing(false)
						  .GraphToEdit(Graph)
						  .GraphEvents(Events);
		GraphEditors.Add(GraphEditor);
	}

	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.DarkGroupBorder")))
		.Padding(
			3.0f
		)[SNew(SVerticalBox)
		  + SVerticalBox::Slot().AutoHeight().Padding(
			  3.0f
		  )[SNew(STextBlock)
				.Text(this, &SGraphFormatterBenchmark::GetPaneTitle, CandidateIndex)
				.ColorAndOpacity(this, &SGraphFormatterBenchmark::GetPaneStatusColor, CandidateIndex)
				.Font(FAppStyle::GetFontStyle(TEXT("HeadingExtraSmall")))]
		  + SVerticalBox::Slot().FillHeight(
			  1.0f
		  )[GraphEditor.IsValid() ? StaticCastSharedRef<SWidget>(GraphEditor.ToSharedRef())
								  : StaticCastSharedRef<SWidget>(SNew(STextBlock).Text(FText::FromString(TEXT("Graph unavailable"))))]
		  + SVerticalBox::Slot().AutoHeight().Padding(
			  3.0f
		  )[SNew(STextBlock)
				.Text(this, &SGraphFormatterBenchmark::GetPaneMetrics, CandidateIndex)
				.Visibility(CandidateIndex == INDEX_NONE ? EVisibility::Visible : TAttribute<EVisibility>(this, &SGraphFormatterBenchmark::GetRevealedVisibility))
				.AutoWrapText(true)]];
}

TSharedRef<SWidget> SGraphFormatterBenchmark::MakeBallot()
{
	TSharedRef<SVerticalBox> Rows = SNew(SVerticalBox);
	for (const FCriterionDefinition& Criterion : Criteria)
	{
		Rows->AddSlot().AutoHeight().Padding(
			1.0f
		)[MakeCriterionRow(Criterion.Key, FText::FromString(Criterion.Label), FText::FromString(Criterion.ToolTip))];
	}

	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush(TEXT("ToolPanel.GroupBorder")))
		.Padding(
			6.0f
		)[SNew(SVerticalBox)
		  + SVerticalBox::Slot().AutoHeight().Padding(
			  3.0f
		  )[SNew(STextBlock)
				.Text(FText::FromString(TEXT("Select one candidate, or select any subset of candidates to record a tie.")))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())]
		  + SVerticalBox::Slot().AutoHeight()[Rows]
		  + SVerticalBox::Slot().AutoHeight().Padding(
			  0.0f, 5.0f
		  )[SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(
				2.0f
			)[SNew(SButton)
				  .Text(FText::FromString(TEXT("Save blind ballot")))
				  .ToolTipText(FText::FromString(TEXT("Save your choices before revealing which formatter is A, B, C, or D.")))
				  .IsEnabled(this, &SGraphFormatterBenchmark::CanSaveBlindBallot)
				  .OnClicked(this, &SGraphFormatterBenchmark::SaveBallot)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(
				2.0f
			)[SNew(SButton)
				  .Text(FText::FromString(TEXT("Reveal formatter mapping")))
				  .ToolTipText(FText::FromString(TEXT("Reveal identities and metrics. This permanently ends blind voting for this run.")))
				  .OnClicked(this, &SGraphFormatterBenchmark::RevealMapping)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(
				2.0f
			)[SNew(SButton).Text(FText::FromString(TEXT("Zoom all to fit"))).OnClicked(this, &SGraphFormatterBenchmark::ZoomAllToFit)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(
				2.0f
			)[SNew(SButton)
				  .Text(FText::FromString(TEXT("Capture PNGs")))
				  .ToolTipText(FText::FromString(TEXT("Save the original and blinded A/B/C/D graph panes as PNG artifacts.")))
				  .OnClicked(this, &SGraphFormatterBenchmark::CaptureScreenshots)]
			+ SHorizontalBox::Slot()
				  .FillWidth(1.0f)
				  .VAlign(VAlign_Center)
				  .Padding(8.0f, 0.0f)[SNew(STextBlock).Text_Lambda([this]() { return StatusText; }).AutoWrapText(true)]]
		  + SVerticalBox::Slot().AutoHeight().Padding(
			  2.0f
		  )[SNew(STextBlock)
				.Text(FText::FromString(FString::Printf(TEXT("Artifacts: %s"), *Run->ReportDirectory)))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())]];
}

TSharedRef<SWidget> SGraphFormatterBenchmark::MakeCriterionRow(const FString& Key, const FText& Label, const FText& ToolTip)
{
	const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
	Row->AddSlot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(3.0f)[SNew(STextBlock).Text(Label).ToolTipText(ToolTip)];
	for (const FBenchmarkCandidate& Candidate : Run->Candidates)
	{
		Row->AddSlot().AutoWidth().Padding(2.0f)[MakeChoiceButton(Key, Candidate.BlindLabel)];
	}
	Row->AddSlot().AutoWidth().Padding(2.0f)[MakeChoiceButton(Key, AllCandidatesChoice)];
	return Row;
}

TSharedRef<SWidget> SGraphFormatterBenchmark::MakeChoiceButton(const FString& Criterion, const FString& Choice)
{
	const bool bAllCandidates = Choice == AllCandidatesChoice;
	return SNew(SButton)
		.Text(FText::FromString(bAllCandidates ? TEXT("All tied") : Choice))
		.ToolTipText(
			FText::FromString(
				bAllCandidates ? TEXT("Select or clear every candidate for this criterion.")
							   : TEXT("Toggle this candidate. Select any additional candidates to record a tie.")
			)
		)
		.ButtonColorAndOpacity(this, &SGraphFormatterBenchmark::GetChoiceColor, Criterion, Choice)
		.IsEnabled(this, &SGraphFormatterBenchmark::IsBlindJudging)
		.OnClicked(this, &SGraphFormatterBenchmark::SelectChoice, Criterion, Choice);
}

FText SGraphFormatterBenchmark::GetPaneTitle(const int32 CandidateIndex) const
{
	if (CandidateIndex == INDEX_NONE) { return FText::FromString(TEXT("Original reference (unchanged)")); }
	if (!Run->Candidates.IsValidIndex(CandidateIndex)) { return FText::FromString(TEXT("Unknown candidate")); }
	const FBenchmarkCandidate& Candidate = Run->Candidates[CandidateIndex];
	FString Title = FString::Printf(TEXT("Candidate %s"), *Candidate.BlindLabel);
	if (bMappingRevealed)
	{
		Title += FString::Printf(
			TEXT(" - %s - %s - %.1f ms"),
			DescribeBackend(Candidate.Backend),
			DescribeCandidateOutcome(Candidate.GetOutcome()),
			Candidate.DurationMilliseconds
		);
	}
	return FText::FromString(Title);
}

FText SGraphFormatterBenchmark::GetPaneMetrics(const int32 CandidateIndex) const
{
	if (CandidateIndex == INDEX_NONE) { return FormatMetrics(Run->OriginalMetrics); }
	if (!Run->Candidates.IsValidIndex(CandidateIndex)) { return FText::GetEmpty(); }
	const FBenchmarkCandidate& Candidate = Run->Candidates[CandidateIndex];
	FString Result = FormatMetrics(Candidate.Metrics).ToString();
	if (!Candidate.Diagnostics.IsEmpty()) { Result += TEXT("\n") + FString::Join(Candidate.Diagnostics, TEXT(" | ")); }
	return FText::FromString(Result);
}

FSlateColor SGraphFormatterBenchmark::GetPaneStatusColor(const int32 CandidateIndex) const
{
	if (CandidateIndex == INDEX_NONE || !Run->Candidates.IsValidIndex(CandidateIndex))
	{
		return FSlateColor::UseForeground();
	}
	switch (Run->Candidates[CandidateIndex].GetOutcome())
	{
		case EBenchmarkCandidateOutcome::ValidLayoutChange:
			return FSlateColor::UseForeground();
		case EBenchmarkCandidateOutcome::SafeNoOp:
			return FSlateColor(FLinearColor(1.0f, 0.65f, 0.1f));
		case EBenchmarkCandidateOutcome::Invalid:
			return FSlateColor(FLinearColor(1.0f, 0.2f, 0.15f));
		case EBenchmarkCandidateOutcome::Unsupported:
			return FSlateColor(FLinearColor(0.6f, 0.6f, 0.6f));
	}
	return FSlateColor::UseForeground();
}

FSlateColor SGraphFormatterBenchmark::GetChoiceColor(FString Criterion, FString Choice) const
{
	const TSet<FString>* Selected = Choices.Find(Criterion);
	const bool bSelected =
		Selected != nullptr
		&& (Choice == AllCandidatesChoice ? Selected->Num() == Run->Candidates.Num() : Selected->Contains(Choice));
	return bSelected ? FSlateColor(FLinearColor(0.15f, 0.55f, 0.95f, 1.0f)) : FSlateColor(FLinearColor::White);
}

EVisibility SGraphFormatterBenchmark::GetRevealedVisibility() const
{ return bMappingRevealed ? EVisibility::Visible : EVisibility::Collapsed; }

FReply SGraphFormatterBenchmark::SelectChoice(FString Criterion, FString Choice)
{
	if (Choice != AllCandidatesChoice && !IsCandidateChoice(Choice)) { return FReply::Handled(); }

	TSet<FString>& Selected = Choices.FindOrAdd(Criterion);
	if (Choice == AllCandidatesChoice)
	{
		if (Selected.Num() == Run->Candidates.Num()) { Selected.Reset(); }
		else
		{
			Selected.Reset();
			for (const FBenchmarkCandidate& Candidate : Run->Candidates)
			{
				Selected.Add(Candidate.BlindLabel);
			}
		}
	}
	else if (Selected.Contains(Choice)) { Selected.Remove(Choice); }
	else
	{
		Selected.Add(MoveTemp(Choice));
	}
	StatusText = FText::FromString(
		IsBallotComplete() ? TEXT("Ballot complete; save it before revealing.") : TEXT("Selection updated.")
	);
	return FReply::Handled();
}

FReply SGraphFormatterBenchmark::SaveBallot()
{
	if (!CanSaveBlindBallot())
	{
		StatusText = FText::FromString(
			bMappingRevealed ? TEXT("This run has been revealed; its blind ballot is locked.")
							 : TEXT("Select at least one of A, B, C, or D for every criterion before saving.")
		);
		return FReply::Handled();
	}
	const TValueOrError<void, FString> Captured = CaptureScreenshotsNow();
	const TValueOrError<void, FString> Saved =
		Run->SaveBallot(Choices, bMappingRevealed ? EBallotMapping::Revealed : EBallotMapping::Hidden);
	if (Saved.HasError())
	{
		StatusText = FText::FromString(Saved.GetError());
		return FReply::Handled();
	}
	StatusText = FText::FromString(
		Captured.HasValue()
			? FString::Printf(TEXT("Ballot and %d PNGs saved to %s"), GraphEditors.Num(), *Run->ReportDirectory)
			: FString::Printf(TEXT("Ballot saved, but PNG capture failed: %s"), *Captured.GetError())
	);
	return FReply::Handled();
}

FReply SGraphFormatterBenchmark::RevealMapping()
{
	const TValueOrError<void, FString> Captured = CaptureScreenshotsNow();
	bMappingRevealed = true;
	const FString RevealStatus =
		Captured.HasValue()
			? FString::Printf(
				  TEXT("Mapping and objective metrics revealed; %d PNGs were saved. Your judgment remains primary."),
				  GraphEditors.Num()
			  )
			: FString::Printf(TEXT("Mapping revealed, but PNG capture failed: %s"), *Captured.GetError());
	StatusText = FText::FromString(RevealStatus);
	return FReply::Handled();
}

FReply SGraphFormatterBenchmark::ZoomAllToFit()
{
	const TValueOrError<void, FString> Viewed = ApplyCommonView();
	if (Viewed.HasError()) { StatusText = FText::FromString(Viewed.GetError()); }
	return FReply::Handled();
}

TValueOrError<void, FString> SGraphFormatterBenchmark::ApplyCommonView()
{
	const int32 ExpectedPaneCount = Run.IsValid() ? Run->Candidates.Num() + 1 : 0;
	if (!Run.IsValid() || GraphEditors.Num() != ExpectedPaneCount)
	{
		return MakeError(FString::Printf(TEXT("The %d benchmark graph panes are unavailable."), ExpectedPaneCount));
	}
	TValueOrError<void, FString> Refreshed = Run->RefreshRenderedResults(GraphEditors);
	if (Refreshed.HasError()) { return MakeError(Refreshed.StealError()); }
	TValueOrError<FPaneExtents, FString> Extents = MeasurePanes(*Run, GraphEditors);
	if (Extents.HasError()) { return MakeError(Extents.StealError()); }
	const float Zoom = CommonZoomFor(Extents.GetValue());
	for (int32 Index = 0; Index < GraphEditors.Num(); ++Index)
	{
		CenterPane(*GraphEditors[Index], Extents.GetValue().ContentBounds[Index], Zoom);
	}
	return MakeValue();
}

FReply SGraphFormatterBenchmark::CaptureScreenshots()
{
	const TValueOrError<void, FString> Captured = CaptureScreenshotsNow();
	StatusText = FText::FromString(
		Captured.HasValue() ? FString::Printf(TEXT("%d PNGs saved to %s"), GraphEditors.Num(), *Run->ReportDirectory)
							: Captured.GetError()
	);
	return FReply::Handled();
}

TValueOrError<void, FString> SGraphFormatterBenchmark::CaptureScreenshotsNow()
{
	if (bScreenshotsCaptured) { return MakeValue(); }
	const int32 ExpectedPaneCount = Run.IsValid() ? Run->Candidates.Num() + 1 : 0;
	if (!Run.IsValid() || GraphEditors.Num() != ExpectedPaneCount)
	{
		return MakeError(
			FString::Printf(TEXT("The %d graph panes are not available for screenshot capture."), ExpectedPaneCount)
		);
	}
	TValueOrError<void, FString> Viewed = ApplyCommonView();
	if (Viewed.HasError()) { return MakeError(Viewed.StealError()); }
	IFileManager::Get().MakeDirectory(*Run->ReportDirectory, true);
	TArray<FString> Errors = CapturePanes(*Run, GraphEditors);
	if (!Errors.IsEmpty()) { Run->Diagnostics.Add(FString::Join(Errors, TEXT(" | "))); }
	TValueOrError<void, FString> Saved = Run->SaveManifest();
	if (Saved.HasError()) { Errors.Add(Saved.StealError()); }
	bScreenshotsCaptured = Errors.IsEmpty();
	if (!Errors.IsEmpty()) { return MakeError(FString::Join(Errors, TEXT(" | "))); }
	return MakeValue();
}

bool SGraphFormatterBenchmark::IsBallotComplete() const
{
	for (const FCriterionDefinition& Criterion : Criteria)
	{
		const TSet<FString>* Selected = Choices.Find(Criterion.Key);
		if (Selected == nullptr || Selected->IsEmpty()) { return false; }
	}
	return true;
}

bool SGraphFormatterBenchmark::IsCandidateChoice(const FString& Choice) const
{
	return Run.IsValid()
		&& Run->Candidates.ContainsByPredicate([&Choice](const FBenchmarkCandidate& Candidate)
											   { return Candidate.BlindLabel == Choice; });
}

bool SGraphFormatterBenchmark::CanSaveBlindBallot() const { return !bMappingRevealed && IsBallotComplete(); }

bool SGraphFormatterBenchmark::IsBlindJudging() const { return !bMappingRevealed; }

void SGraphFormatterBenchmark::Tick(const FGeometry& AllottedGeometry, const double CurrentTime, const float DeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, CurrentTime, DeltaTime);
	if (InitialViewAttemptsRemaining <= 0) { return; }
	--InitialViewAttemptsRemaining;
	const TValueOrError<void, FString> Viewed = ApplyCommonView();
	if (Viewed.HasError())
	{
		SuccessfulCommonViewPasses = 0;
		if (InitialViewAttemptsRemaining == 0) { StatusText = FText::FromString(Viewed.GetError()); }
		return;
	}
	++SuccessfulCommonViewPasses;
	if (SuccessfulCommonViewPasses < 2) { return; }
	InitialViewAttemptsRemaining = 0;
	const TValueOrError<void, FString> Captured = CaptureScreenshotsNow();
	StatusText = FText::FromString(
		Captured.HasValue()
			? FString::Printf(TEXT("Objective metrics and %d normalized PNGs saved to %s"), GraphEditors.Num(), *Run->ReportDirectory)
			: Captured.GetError()
	);
}
} // namespace GraphFormatter::Benchmark
