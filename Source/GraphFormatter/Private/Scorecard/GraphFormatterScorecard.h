/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UEdGraph;

namespace GraphFormatter::K2
{
struct FGraphGeometrySnapshot;
struct FK2FormatResult;
} // namespace GraphFormatter::K2

namespace GraphFormatter::Scorecard
{
/** One graph state (nodes and rendered wires) in the scorecard file format; null geometry uses saved sizes. */
[[nodiscard]]
TSharedRef<FJsonObject> ExportGraphState(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot* Geometry);

[[nodiscard]]
TSharedRef<FJsonObject> ExportFormatResult(const K2::FK2FormatResult& Result);

/** Writes a scorecard graph record so `scorecard.py render` and the metrics read it. */
bool WriteGraphRecord(const TSharedRef<FJsonObject>& Record, const FString& Path);
} // namespace GraphFormatter::Scorecard
