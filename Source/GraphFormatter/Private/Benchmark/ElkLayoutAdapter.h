/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#pragma once

#include "CoreMinimal.h"

class UEdGraph;
class UFormatterSettings;

namespace GraphFormatter::K2
{
struct FGraphGeometrySnapshot;
}

namespace GraphFormatter::Benchmark
{
inline constexpr const TCHAR* ElkJsVersion = TEXT("0.12.0");

struct FElkLayoutResult
{
	bool bSucceeded = false;
	int32 PositionedNodes = 0;
	int32 SubmittedPorts = 0;
	int32 MeasuredPorts = 0;
	int32 SubmittedEdges = 0;
	int32 EdgesWithRoutes = 0;
	int32 MaterializedRoutes = 0;
	int32 CreatedKnots = 0;
	int32 KnotLimitRejections = 0;
	FString NodeExecutable;
	TArray<FString> Diagnostics;
};

enum class EBoundedProcessStatus : uint8
{
	Exited,
	LaunchFailed,
	TimedOut,
};

struct FBoundedProcessRequest
{
	FString Executable;
	FString Arguments;
	FString WorkingDirectory;
	double TimeoutSeconds = 0.0;
};

struct FBoundedProcessResult
{
	EBoundedProcessStatus Status = EBoundedProcessStatus::LaunchFailed;
	int32 ReturnCode = INDEX_NONE;
	uint32 ProcessId = 0;
	FString StdOut;
	FString StdErr;
};

[[nodiscard]]
const TCHAR* DescribeBoundedProcessStatus(EBoundedProcessStatus Status) noexcept;

[[nodiscard]]
FBoundedProcessResult RunBoundedProcess(const FBoundedProcessRequest& Request);

[[nodiscard]]
FElkLayoutResult RunElkLayeredLayout(
	UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry, const UFormatterSettings& Settings, const FString& ArtifactDirectory
);
} // namespace GraphFormatter::Benchmark
