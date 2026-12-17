// Copyright Unknown Worlds, Inc. All rights reserved.

#pragma once

#include "CoreMinimal.h"
#include "GraphFormatterFileWrite.h"

class FJsonObject;
class UEdGraph;

namespace GraphFormatter::K2
{
struct FGraphGeometrySnapshot;
struct FK2FormatResult;
} // namespace GraphFormatter::K2

namespace GraphFormatter::Scorecard
{
[[nodiscard]]
TSharedRef<FJsonObject> ExportGraphState(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot* Geometry);

[[nodiscard]]
TSharedRef<FJsonObject> ExportFormatResult(const K2::FK2FormatResult& Result);

EFileWrite WriteGraphRecord(const TSharedRef<FJsonObject>& Record, const FString& Path);
} // namespace GraphFormatter::Scorecard
