/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "Benchmark/GraphFormatterBenchmarkMetrics.h"
#include "CoreMinimal.h"
#include "K2/GraphGeometrySnapshot.h"
#include "Templates/ValueOrError.h"
#include "UObject/GCObject.h"

class SGraphEditor;
class UBlueprint;
class UEdGraph;

namespace GraphFormatter::Benchmark
{
enum class EFormatterBackend : uint8
{
	GraphFormatter,
	BlueprintAutoLayout,
	GraphFormatterLibavoid,
	ElkLayered,
};

enum class EBenchmarkCandidateOutcome : uint8
{
	ValidLayoutChange,
	SafeNoOp,
	Invalid,
	Unsupported,
};

enum class EBallotMapping : uint8
{
	Hidden,
	Revealed,
};

enum class ELayoutChange : uint8
{
	Unchanged,
	Changed,
};

[[nodiscard]]
ELayoutChange DetectLayoutChange(const UEdGraph& Original, const UEdGraph& Candidate);

[[nodiscard]]
const TCHAR* DescribeBackend(EFormatterBackend Backend) noexcept;

[[nodiscard]]
const TCHAR* DescribeCandidateOutcome(EBenchmarkCandidateOutcome Outcome) noexcept;

struct FBenchmarkCandidate
{
	EFormatterBackend Backend = EFormatterBackend::GraphFormatter;
	FString BlindLabel;
	FString DisplayName;
	FString Description;
	TObjectPtr<UBlueprint> Blueprint;
	UEdGraph* Graph = nullptr;
	K2::FGraphGeometrySnapshot Geometry;
	FGraphQualityMetrics Metrics;
	ELayoutChange LayoutChange = ELayoutChange::Unchanged;
	double DurationMilliseconds = 0.0;
	bool bSucceeded = false;
	bool bTopologyPreserved = false;
	bool bReadabilitySafetyPassed = true;
	// The backend does not handle this input (for example a graph with no execution root); that is not a layout failure.
	bool bUnsupportedInput = false;
	FString ScreenshotFilename;
	FIntPoint ScreenshotSize = FIntPoint::ZeroValue;
	TMap<FString, FString> Configuration;
	TMap<FString, double> NumericConfiguration;
	TMap<FString, double> Telemetry;
	TArray<FString> Diagnostics;

	[[nodiscard]]
	bool IsValid() const noexcept
	{ return bSucceeded && bTopologyPreserved && bReadabilitySafetyPassed; }

	[[nodiscard]]
	EBenchmarkCandidateOutcome GetOutcome() const noexcept
	{
		if (!IsValid())
		{
			return bUnsupportedInput ? EBenchmarkCandidateOutcome::Unsupported : EBenchmarkCandidateOutcome::Invalid;
		}
		return LayoutChange == ELayoutChange::Changed ? EBenchmarkCandidateOutcome::ValidLayoutChange
													  : EBenchmarkCandidateOutcome::SafeNoOp;
	}
};

class FGraphFormatterBenchmarkRun final
	: public FGCObject
	, public TSharedFromThis<FGraphFormatterBenchmarkRun>
{
public:
	FString RunId;
	FString SourceAssetPath;
	FString SourceGraphName;
	FString ReportDirectory;
	int32 CellSize = 0;
	TObjectPtr<UBlueprint> OriginalBlueprint;
	UEdGraph* OriginalGraph = nullptr;
	K2::FGraphGeometrySnapshot OriginalGeometry;
	FGraphQualityMetrics OriginalMetrics;
	FString OriginalScreenshotFilename;
	FIntPoint OriginalScreenshotSize = FIntPoint::ZeroValue;
	TArray<FBenchmarkCandidate> Candidates;
	TArray<FString> Diagnostics;

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override;

	[[nodiscard]]
	TValueOrError<void, FString> SaveBallot(const TMap<FString, TSet<FString>>& Choices, EBallotMapping Mapping) const;

	[[nodiscard]]
	TValueOrError<void, FString> SaveManifest() const;

	[[nodiscard]]
	TValueOrError<void, FString> RefreshRenderedResults(TConstArrayView<TSharedPtr<SGraphEditor>> GraphEditors);
};

using FBenchmarkRunOrError = TValueOrError<TSharedRef<FGraphFormatterBenchmarkRun>, FString>;

class FGraphFormatterBenchmark
{
public:
	[[nodiscard]]
	static TValueOrError<void, FString> Open(SGraphEditor& SourceEditor, UObject& ContextObject);

	[[nodiscard]]
	static FBenchmarkRunOrError CreateRun(SGraphEditor& SourceEditor, UObject& ContextObject);

	[[nodiscard]]
	static FBenchmarkRunOrError CreateHeadlessRun(
		UBlueprint& SourceBlueprint, UEdGraph& SourceGraph, const K2::FGraphGeometrySnapshot& SourceGeometry
	);

	[[nodiscard]]
	static TValueOrError<void, FString> ValidateGeometryForComparison(
		const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry
	);
};
} // namespace GraphFormatter::Benchmark
