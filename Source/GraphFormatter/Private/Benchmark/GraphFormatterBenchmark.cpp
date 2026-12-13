/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "Benchmark/GraphFormatterBenchmark.h"

#include "Benchmark/ElkLayoutAdapter.h"
#include "Benchmark/SGraphFormatterBenchmark.h"
#include "BlueprintAutoLayout.h"
#include "Dom/JsonObject.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "FormatterSettings.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphFormattingStyle.h"
#include "GraphEditor.h"
#include "GraphFormatterAdaptagrams.h"
#include "HAL/FileManager.h"
#include "K2/K2GraphFormatter.h"
#include "K2/K2RerouteRouter.h"
#include "K2/TransientBlueprintCopy.h"
#include "K2Node.h"
#include "K2Node_Knot.h"

#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "SGraphPanel.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SWindow.h"

namespace GraphFormatter::Benchmark
{
namespace BenchmarkPrivate
{
constexpr double FallbackNodeWidth = 160.0;
constexpr double FallbackNodeHeight = 80.0;
constexpr double FallbackPinTop = 32.0;
constexpr double FallbackPinPitch = 24.0;
constexpr double BenchmarkWindowWidth = 1900.0;
constexpr double BenchmarkWindowHeight = 1200.0;

enum class ERunManifest : uint8
{
	Skip,
	Write,
};

[[nodiscard]]
const TCHAR* BackendStableId(const EFormatterBackend Backend) noexcept
{
	switch (Backend)
	{
		case EFormatterBackend::GraphFormatter:
			return TEXT("graph_formatter_native");
		case EFormatterBackend::BlueprintAutoLayout:
			return TEXT("blueprint_auto_layout_0_6_9");
		case EFormatterBackend::GraphFormatterLibavoid:
			return TEXT("graph_formatter_libavoid");
		case EFormatterBackend::ElkLayered:
			return TEXT("elk_layered_0_12_0");
	}
	return TEXT("unknown");
}

[[nodiscard]]
const TCHAR* CandidateOutcomeStableId(const EBenchmarkCandidateOutcome Outcome) noexcept
{
	switch (Outcome)
	{
		case EBenchmarkCandidateOutcome::ValidLayoutChange:
			return TEXT("valid_layout_change");
		case EBenchmarkCandidateOutcome::SafeNoOp:
			return TEXT("safe_no_op");
		case EBenchmarkCandidateOutcome::Invalid:
			return TEXT("invalid");
		case EBenchmarkCandidateOutcome::Unsupported:
			return TEXT("unsupported");
	}
	return TEXT("unknown");
}

struct FLibavoidBinding
{
	UEdGraphPin* OutputPin = nullptr;
	UEdGraphPin* InputPin = nullptr;
	FString StableKey;
	bool bExecution = false;
};

[[nodiscard]]
FString PinIdentity(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const FString NodeId = Node != nullptr && Node->NodeGuid.IsValid()
							 ? Node->NodeGuid.ToString(EGuidFormats::Digits)
							 : (Node != nullptr ? Node->GetName() : TEXT("NoNode"));
	const FString PinId = Pin.PinId.IsValid() ? Pin.PinId.ToString(EGuidFormats::Digits) : Pin.PinName.ToString();
	return FString::Printf(TEXT("%s:%s:%d"), *NodeId, *PinId, static_cast<int32>(Pin.Direction.GetValue()));
}

void ResolveTopologyTargets(const UEdGraphPin& InputPin, TSet<const UEdGraphPin*>& Visited, TArray<const UEdGraphPin*>& OutTargets)
{
	if (Visited.Contains(&InputPin)) { return; }
	Visited.Add(&InputPin);
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(InputPin.GetOwningNodeUnchecked());
	if (Knot == nullptr || &InputPin != Knot->GetInputPin())
	{
		OutTargets.Add(&InputPin);
		return;
	}
	if (const UEdGraphPin* OutputPin = Knot->GetOutputPin())
	{
		for (const UEdGraphPin* LinkedPin : OutputPin->LinkedTo)
		{
			if (LinkedPin != nullptr) { ResolveTopologyTargets(*LinkedPin, Visited, OutTargets); }
		}
	}
}

[[nodiscard]]
TArray<FString> CaptureLogicalTopology(const UEdGraph& Graph)
{
	TArray<FString> Links;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || Node->IsA<UK2Node_Knot>()) { continue; }
		for (const UEdGraphPin* OutputPin : Node->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* LinkedPin : OutputPin->LinkedTo)
			{
				if (LinkedPin == nullptr) { continue; }
				TSet<const UEdGraphPin*> Visited;
				TArray<const UEdGraphPin*> Targets;
				ResolveTopologyTargets(*LinkedPin, Visited, Targets);
				for (const UEdGraphPin* Target : Targets)
				{
					Links.Add(PinIdentity(*OutputPin) + TEXT("->") + PinIdentity(*Target));
				}
			}
		}
	}
	Links.Sort();
	return Links;
}

[[nodiscard]]
FString NodeLayoutIdentity(const UEdGraphNode& Node)
{ return Node.NodeGuid.IsValid() ? Node.NodeGuid.ToString(EGuidFormats::Digits) : Node.GetName(); }

void AddLinkLayoutState(const UEdGraphNode& Node, TArray<FString>& State)
{
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
		for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
		{
			if (LinkedPin != nullptr)
			{
				State.Add(TEXT("link|") + PinIdentity(*Pin) + TEXT("->") + PinIdentity(*LinkedPin));
			}
		}
	}
}

void AddNodeLayoutState(const UEdGraphNode& Node, TArray<FString>& State)
{
	const bool bComment = Node.IsA<UEdGraphNode_Comment>();
	State.Add(
		FString::Printf(
			TEXT("node|%s|%s|%d|%d|%d|%d"),
			*NodeLayoutIdentity(Node),
			*Node.GetClass()->GetPathName(),
			Node.NodePosX,
			Node.NodePosY,
			bComment ? Node.NodeWidth : 0,
			bComment ? Node.NodeHeight : 0
		)
	);
	AddLinkLayoutState(Node, State);
}

[[nodiscard]]
TArray<FString> CaptureLayoutState(const UEdGraph& Graph)
{
	TArray<FString> State;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		if (const UEdGraphNode* Node = NodePointer.Get()) { AddNodeLayoutState(*Node, State); }
	}
	State.Sort();
	return State;
}

[[nodiscard]]
TOptional<TSet<UEdGraphNode*>> BenchmarkScope(UEdGraph& Graph)
{
	if (Cast<UEdGraphSchema_K2>(Graph.GetSchema()) == nullptr) { return {}; }
	TSet<UEdGraphNode*> Scope;
	int32 SemanticNodeCount = 0;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr) { continue; }
		if (!Node->IsA<UK2Node>() && !Node->IsA<UEdGraphNode_Comment>()) { return {}; }
		Scope.Add(Node);
		SemanticNodeCount += Node->IsA<UEdGraphNode_Comment>() ? 0 : 1;
	}
	if (SemanticNodeCount < 2) { return {}; }
	return Scope;
}

[[nodiscard]]
FVector2D RectSize(const FSlateRect& Rect)
{ return FVector2D(Rect.Right - Rect.Left, Rect.Bottom - Rect.Top); }

[[nodiscard]]
FVector2D ResolveNodeSize(const UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry)
{
	if (const K2::FGraphNodeGeometrySnapshot* NodeGeometry = Geometry.FindNode(&Node))
	{
		if (NodeGeometry->Bounds.IsSet()) { return RectSize(NodeGeometry->Bounds.GetValue()); }
	}
	if (Node.IsA<UK2Node_Knot>()) { return FVector2D(K2::RerouteKnotWidth, K2::RerouteKnotHeight); }
	return FVector2D(
		Node.NodeWidth > 0 ? static_cast<double>(Node.NodeWidth) : FallbackNodeWidth,
		Node.NodeHeight > 0 ? static_cast<double>(Node.NodeHeight) : FallbackNodeHeight
	);
}

void SeedMeasuredNodeSizes(UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry)
{
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || Node->IsA<UK2Node_Knot>()) { continue; }
		const FVector2D Size = ResolveNodeSize(*Node, Geometry);
		Node->NodeWidth = FMath::Max(1, FMath::RoundToInt32(Size.X));
		Node->NodeHeight = FMath::Max(1, FMath::RoundToInt32(Size.Y));
	}
}

[[nodiscard]]
int32 DirectionOrdinal(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return 0; }
	int32 Ordinal = 0;
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate == &Pin) { break; }
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction) { ++Ordinal; }
	}
	return Ordinal;
}

[[nodiscard]]
FVector2D ResolvePinAnchor(const UEdGraphPin& Pin, const K2::FGraphGeometrySnapshot& Geometry)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return FVector2D::ZeroVector; }
	const FVector2D Position(Node->NodePosX, Node->NodePosY);
	if (const K2::FGraphPinGeometrySnapshot* PinGeometry = Geometry.FindPin(&Pin))
	{
		return Position + PinGeometry->NodeOffset;
	}
	const FVector2D Size = ResolveNodeSize(*Node, Geometry);
	if (Node->IsA<UK2Node_Knot>()) { return Position + Size * 0.5; }
	const double MaximumY = FMath::Max(FallbackPinTop, Size.Y - FallbackPinPitch * 0.5);
	const double Y = FMath::Clamp(
		FallbackPinTop + static_cast<double>(DirectionOrdinal(Pin)) * FallbackPinPitch, FallbackPinTop, MaximumY
	);
	return Position + FVector2D(Pin.Direction == EGPD_Input ? 0.0 : Size.X, Y);
}

[[nodiscard]]
FString StableEdgeKey(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin)
{ return FString::Printf(TEXT("libavoid:%s->%s"), *PinIdentity(OutputPin), *PinIdentity(InputPin)); }

struct FLibavoidProblem
{
	TArray<FGraphFormatterAdaptagramsObstacle> Obstacles;
	TArray<FGraphFormatterAdaptagramsConnection> Connections;
	TArray<FLibavoidBinding> Bindings;
	TArray<K2::FRerouteObstacle> NativeObstacles;
	TSet<UEdGraphNode*> Scope;
};

[[nodiscard]]
bool IsLibavoidObstacleNode(const UEdGraphNode& Node)
{ return !Node.IsA<UEdGraphNode_Comment>() && !Node.IsA<UK2Node_Knot>(); }

void AddLibavoidObstacle(UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry, FLibavoidProblem& Problem)
{
	FGraphFormatterAdaptagramsObstacle& Obstacle = Problem.Obstacles.AddDefaulted_GetRef();
	Obstacle.Minimum = FVector2D(Node.NodePosX, Node.NodePosY);
	Obstacle.Maximum = Obstacle.Minimum + ResolveNodeSize(Node, Geometry);
	K2::FRerouteObstacle& NativeObstacle = Problem.NativeObstacles.AddDefaulted_GetRef();
	NativeObstacle.Node = &Node;
	NativeObstacle.Bounds = FBox2D(Obstacle.Minimum, Obstacle.Maximum);
	Problem.Scope.Add(&Node);
}

[[nodiscard]]
bool IsDirectLibavoidWire(const UEdGraphPin& InputPin)
{
	if (InputPin.Direction != EGPD_Input || InputPin.LinkedTo.Num() != 1) { return false; }
	const UEdGraphNode* Target = InputPin.GetOwningNodeUnchecked();
	return Target != nullptr && !Target->IsA<UK2Node_Knot>();
}

[[nodiscard]]
bool IsExecutionCategory(const UEdGraphPin& Pin)
{ return Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }

void AddLibavoidConnection(
	UEdGraphPin& OutputPin, UEdGraphPin& InputPin, const K2::FGraphGeometrySnapshot& Geometry, FLibavoidProblem& Problem
)
{
	FLibavoidBinding& Binding = Problem.Bindings.AddDefaulted_GetRef();
	Binding.OutputPin = &OutputPin;
	Binding.InputPin = &InputPin;
	Binding.StableKey = StableEdgeKey(OutputPin, InputPin);
	Binding.bExecution = IsExecutionCategory(OutputPin) && IsExecutionCategory(InputPin);
	FGraphFormatterAdaptagramsConnection& Connection = Problem.Connections.AddDefaulted_GetRef();
	Connection.StableId = Problem.Connections.Num() - 1;
	Connection.Source = ResolvePinAnchor(OutputPin, Geometry);
	Connection.Target = ResolvePinAnchor(InputPin, Geometry);
	Connection.SourceDirection = EGraphFormatterRouteDirection::Right;
	Connection.TargetDirection = EGraphFormatterRouteDirection::Left;
}

void AddLibavoidConnectionsFrom(UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry, FLibavoidProblem& Problem)
{
	for (UEdGraphPin* OutputPin : Node.Pins)
	{
		if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
		for (UEdGraphPin* InputPin : OutputPin->LinkedTo)
		{
			if (InputPin != nullptr && IsDirectLibavoidWire(*InputPin))
			{
				AddLibavoidConnection(*OutputPin, *InputPin, Geometry, Problem);
			}
		}
	}
}

[[nodiscard]]
FLibavoidProblem BuildLibavoidProblem(UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry)
{
	FLibavoidProblem Problem;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && IsLibavoidObstacleNode(*Node)) { AddLibavoidObstacle(*Node, Geometry, Problem); }
	}
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && !Node->IsA<UK2Node_Knot>()) { AddLibavoidConnectionsFrom(*Node, Geometry, Problem); }
	}
	return Problem;
}

[[nodiscard]]
TArray<FVector2D> SimplifyWaypoints(const TArray<FVector2D>& Points)
{
	TArray<FVector2D> Result;
	for (int32 Index = 1; Index + 1 < Points.Num(); ++Index)
	{
		const FVector2D Point = Points[Index];
		if (!Result.IsEmpty() && Result.Last().Equals(Point, 0.5)) { continue; }
		Result.Add(Point);
		while (Result.Num() >= 2)
		{
			const FVector2D Before = Result.Num() == 2 ? Points[0] : Result[Result.Num() - 3];
			const FVector2D Middle = Result[Result.Num() - 2];
			const FVector2D After = Result.Last();
			const bool bCollinearX = FMath::IsNearlyEqual(Before.X, Middle.X, 0.5)
								  && FMath::IsNearlyEqual(Middle.X, After.X, 0.5);
			const bool bCollinearY = FMath::IsNearlyEqual(Before.Y, Middle.Y, 0.5)
								  && FMath::IsNearlyEqual(Middle.Y, After.Y, 0.5);
			if (!bCollinearX && !bCollinearY) { break; }
			Result.RemoveAt(Result.Num() - 2);
		}
	}
	return Result;
}

[[nodiscard]]
K2::FRerouteSettings MakeNativeRoutingSettings(const UFormatterSettings& Settings)
{
	K2::FRerouteSettings Result;
	Result.ObstacleClearance = Settings.K2ObstacleClearance;
	Result.ChannelSpacing = Settings.K2RoutingChannelSpacing;
	Result.MaxKnotsPerWire = Settings.K2MaxGeneratedKnots;
	Result.LongDataWireRankThreshold = Settings.K2LongDataWireRankThreshold;
	Result.PlanningWorkBudget = Settings.K2RoutingPlanningWorkBudget;
	Result.bRouteDataWires = Settings.bRouteDataWires;
	return Result;
}

[[nodiscard]]
TArray<K2::FRerouteEdge> MakeNativeRoutingEdges(
	const TConstArrayView<FLibavoidBinding> Bindings, const TConstArrayView<FGraphFormatterAdaptagramsConnection> Connections
)
{
	TArray<K2::FRerouteEdge> Edges;
	Edges.Reserve(Bindings.Num());
	for (int32 Index = 0; Index < Bindings.Num() && Connections.IsValidIndex(Index); ++Index)
	{
		const FLibavoidBinding& Binding = Bindings[Index];
		K2::FRerouteEdge& Edge = Edges.AddDefaulted_GetRef();
		Edge.OutputPin = Binding.OutputPin;
		Edge.InputPin = Binding.InputPin;
		Edge.OutputAnchor = Connections[Index].Source;
		Edge.InputAnchor = Connections[Index].Target;
		Edge.StableKey = Binding.StableKey;
		Edge.bExecution = Binding.bExecution;
	}
	return Edges;
}

enum class ELibavoidBackendState : uint8
{
	Ran,
	Failed,
};

struct FLibavoidOutcome
{
	K2::FRerouteResult Routes;
	ELibavoidBackendState Backend = ELibavoidBackendState::Ran;
};

[[nodiscard]]
FLibavoidOutcome LibavoidFailure(FString Diagnostic, const int32 SkippedWires)
{
	FLibavoidOutcome Failed;
	Failed.Backend = ELibavoidBackendState::Failed;
	Failed.Routes.SkippedWires = SkippedWires;
	Failed.Routes.Diagnostics.Add(MoveTemp(Diagnostic));
	return Failed;
}

struct FLibavoidProposals
{
	TMap<FString, TArray<FVector2D>> Waypoints;
	int32 KnotLimitRejections = 0;
};

[[nodiscard]]
TSet<FString> RequiredRouteKeysOf(const K2::FReroutePlan& TriggerPlan)
{
	TSet<FString> Keys;
	for (const FString& Key : TriggerPlan.RequiredRouteKeys)
	{
		Keys.Add(Key);
	}
	return Keys;
}

[[nodiscard]]
FLibavoidProposals CollectLibavoidProposals(
	const FGraphFormatterAdaptagramsResult& Routed,
	const TArray<FLibavoidBinding>& Bindings,
	const TSet<FString>& RequiredRouteKeys,
	const int32 MaxKnotsPerWire
)
{
	FLibavoidProposals Proposals;
	for (const FGraphFormatterAdaptagramsRoute& Route : Routed.Routes)
	{
		if (!Bindings.IsValidIndex(Route.StableId)) { continue; }
		const FLibavoidBinding& Binding = Bindings[Route.StableId];
		if (!RequiredRouteKeys.Contains(Binding.StableKey)) { continue; }
		TArray<FVector2D> Waypoints = SimplifyWaypoints(Route.Points);
		if (Waypoints.IsEmpty()) { continue; }
		if (Waypoints.Num() > MaxKnotsPerWire)
		{
			++Proposals.KnotLimitRejections;
			continue;
		}
		Proposals.Waypoints.Add(Binding.StableKey, MoveTemp(Waypoints));
	}
	return Proposals;
}

[[nodiscard]]
TArray<K2::FRerouteEdge> MakeValidationEdges(const TArray<K2::FRerouteEdge>& BaselineEdges, const FLibavoidProposals& Proposals)
{
	TArray<K2::FRerouteEdge> Edges = BaselineEdges;
	for (K2::FRerouteEdge& Edge : Edges)
	{
		if (const TArray<FVector2D>* Waypoints = Proposals.Waypoints.Find(Edge.StableKey))
		{
			Edge.PreferredWaypoints = *Waypoints;
			Edge.bValidatePreferredWaypointsOnly = true;
		}
		else
		{
			Edge.bReservationOnly = true;
		}
	}
	return Edges;
}

class FLibavoidRouting
{
public:
	FLibavoidRouting(FBenchmarkCandidate& InCandidate, UEdGraph& InGraph, const UFormatterSettings& InSettings)
		: Candidate(InCandidate)
		, Graph(InGraph)
		, Settings(InSettings)
		, Problem(BuildLibavoidProblem(InGraph, InCandidate.Geometry))
		, NativeSettings(MakeNativeRoutingSettings(InSettings))
		, BaselineEdges(MakeNativeRoutingEdges(Problem.Bindings, Problem.Connections))
	{
	}

	[[nodiscard]]
	FLibavoidOutcome Run()
	{
		Candidate.Telemetry.Add(TEXT("libavoid_obstacles"), Problem.Obstacles.Num());
		Candidate.Telemetry.Add(TEXT("direct_connections_considered"), Problem.Connections.Num());
		const TSet<FString> RequiredRouteKeys = RequiredRouteKeysOf(PlanNative(BaselineEdges));
		Candidate.Telemetry.Add(TEXT("connections_requiring_routing"), RequiredRouteKeys.Num());
		if (RequiredRouteKeys.IsEmpty())
		{
			Candidate.Diagnostics.Add(
				FString::Printf(
					TEXT("libavoid adapter inspected %d direct wires; none had a routing defect."), Problem.Connections.Num()
				)
			);
			return {};
		}
		const FGraphFormatterAdaptagramsResult Routed = RouteWithLibavoid();
		if (!Routed.bSucceeded) { return LibavoidFailure(Routed.Diagnostic, RequiredRouteKeys.Num()); }
		const FLibavoidProposals Proposals =
			CollectLibavoidProposals(Routed, Problem.Bindings, RequiredRouteKeys, Settings.K2MaxGeneratedKnots);
		Candidate.Telemetry.Add(TEXT("libavoid_routes_with_bends"), Proposals.Waypoints.Num());
		Candidate.Telemetry.Add(TEXT("libavoid_knot_limit_rejections"), Proposals.KnotLimitRejections);
		return AcceptProposals(Proposals, RequiredRouteKeys.Num());
	}

private:
	[[nodiscard]]
	K2::FReroutePlan PlanNative(const TArray<K2::FRerouteEdge>& Edges) const
	{
		return K2::FK2RerouteRouter::Plan(
			Edges, Problem.NativeObstacles, Problem.Scope, NativeSettings, Settings.K2LayoutCellSize
		);
	}

	[[nodiscard]]
	FGraphFormatterAdaptagramsResult RouteWithLibavoid()
	{
		FGraphFormatterAdaptagramsSettings LibavoidSettings;
		LibavoidSettings.ShapeBufferDistance = Settings.K2ObstacleClearance;
		LibavoidSettings.IdealNudgingDistance = Settings.K2RoutingChannelSpacing;
		IGraphFormatterAdaptagramsModule* Adaptagrams = IGraphFormatterAdaptagramsModule::TryLoad();
		if (Adaptagrams == nullptr)
		{
			FGraphFormatterAdaptagramsResult Missing;
			Missing.Diagnostic = TEXT("The GraphFormatterAdaptagrams module could not be loaded.");
			return Missing;
		}
		FGraphFormatterAdaptagramsResult Routed =
			Adaptagrams->RouteOrthogonal(Problem.Obstacles, Problem.Connections, LibavoidSettings);
		Candidate.Diagnostics.Add(Routed.Diagnostic);
		Candidate.Telemetry.Add(TEXT("connections_submitted_to_libavoid"), Problem.Connections.Num());
		return Routed;
	}

	[[nodiscard]]
	FLibavoidOutcome AcceptProposals(const FLibavoidProposals& Proposals, const int32 RequiredRouteCount)
	{
		const TArray<K2::FRerouteEdge> ValidationEdges = MakeValidationEdges(BaselineEdges, Proposals);
		K2::FReroutePlan AcceptedPlan = PlanNative(ValidationEdges);
		AcceptedPlan.SkippedWires = FMath::Max(0, RequiredRouteCount - AcceptedPlan.Routes.Num());
		K2::FRerouteResult Result = K2::FK2RerouteRouter::ApplyPlan(Graph, AcceptedPlan);
		Candidate.Telemetry.Add(TEXT("libavoid_routes_accepted"), Result.RoutedWires);
		Candidate.Telemetry.Add(TEXT("libavoid_knots_created"), Result.CreatedKnots);
		Candidate.Diagnostics.Add(
			FString::Printf(
				TEXT("Conservative adapter: %d/%d defect wires accepted, %d knots created; clear wires stayed direct."),
				Result.RoutedWires,
				RequiredRouteCount,
				Result.CreatedKnots
			)
		);
		return FLibavoidOutcome{ MoveTemp(Result) };
	}

	FBenchmarkCandidate& Candidate;
	UEdGraph& Graph;
	const UFormatterSettings& Settings;
	FLibavoidProblem Problem;
	K2::FRerouteSettings NativeSettings;
	TArray<K2::FRerouteEdge> BaselineEdges;
};

[[nodiscard]]
FLibavoidOutcome ApplyLibavoidRouting(FBenchmarkCandidate& Candidate, const UFormatterSettings& FormatterSettings)
{
	if (Candidate.Graph == nullptr) { return LibavoidFailure(TEXT("The libavoid candidate graph is unavailable."), 0); }
	return FLibavoidRouting(Candidate, *Candidate.Graph, FormatterSettings).Run();
}

void ConfigureBlueprintAutoLayout(
	FBlueprintLayoutConfig& Config, const UFormatterSettings& Settings, const K2::FGraphGeometrySnapshot& Geometry
)
{
	const int32 CellSize = Settings.K2LayoutCellSize;
	Config.NodePaddingX = FMath::Max(Settings.K2HorizontalSpacing, CellSize);
	Config.NodePaddingY = CellSize;
	Config.BranchExtraPaddingY = CellSize;
	Config.RootExtraPaddingY = CellSize * 2;
	Config.PureNodeGapX = CellSize;
	Config.PureNodePaddingY = CellSize;
	Config.CommentPadding = Settings.K2CommentPadding;
	Config.RerouteObstacleMargin = Settings.K2ObstacleClearance;
	Config.LayeredRankSpacingX = static_cast<float>(Config.NodePaddingX);
	Config.LayeredNodeSpacingY = static_cast<float>(Config.NodePaddingY);
	Config.bUseLayeredEngine = true;
	Config.bMaterializeLongEdges = true;
	Config.PinYOffsetResolver = [&Geometry](const UEdGraphPin& Pin) -> TOptional<float>
	{
		const K2::FGraphPinGeometrySnapshot* PinGeometry = Geometry.FindPin(&Pin);
		return PinGeometry != nullptr ? TOptional<float>{ static_cast<float>(PinGeometry->NodeOffset.Y) }
									  : TOptional<float>{};
	};
}

[[nodiscard]]
FIntPoint FindLayoutAnchor(const UEdGraph& Graph)
{
	FIntPoint Anchor(MAX_int32, MAX_int32);
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || Node->IsA<UEdGraphNode_Comment>() || Node->IsA<UK2Node_Knot>()) { continue; }
		Anchor.X = FMath::Min(Anchor.X, Node->NodePosX);
		Anchor.Y = FMath::Min(Anchor.Y, Node->NodePosY);
	}
	return Anchor.X == MAX_int32 ? FIntPoint::ZeroValue : Anchor;
}

struct FCandidateDescriptionInputs
{
	const FGraphFormattingStyle& EffectiveStyle;
	const UFormatterSettings& Settings;
	int32 InitialSemanticNodeCount = 0;
	int32 InitialLogicalWireCount = 0;
};

void DescribeSharedConfiguration(FBenchmarkCandidate& Candidate, const FCandidateDescriptionInputs& Inputs)
{
	const UFormatterSettings& Settings = Inputs.Settings;
	Candidate.Configuration.Add(TEXT("scope"), TEXT("whole active K2 graph"));
	Candidate.Configuration.Add(TEXT("geometry"), TEXT("source Slate snapshot remapped by node and pin identity"));
	Candidate.NumericConfiguration.Add(TEXT("layout_cell_size"), Settings.K2LayoutCellSize);
	Candidate.NumericConfiguration.Add(TEXT("horizontal_spacing"), Settings.K2HorizontalSpacing);
	Candidate.NumericConfiguration.Add(TEXT("vertical_spacing"), Settings.K2LayoutCellSize);
	Candidate.NumericConfiguration.Add(TEXT("branch_spacing"), Settings.K2LayoutCellSize);
	Candidate.NumericConfiguration.Add(
		TEXT("component_spacing"), Settings.K2LayoutCellSize * Inputs.EffectiveStyle.EventGroupGridCells
	);
	Candidate.NumericConfiguration.Add(TEXT("obstacle_clearance"), Settings.K2ObstacleClearance);
	Candidate.NumericConfiguration.Add(TEXT("routing_channel_spacing"), Settings.K2RoutingChannelSpacing);
	Candidate.NumericConfiguration.Add(TEXT("maximum_knots_per_wire"), Settings.K2MaxGeneratedKnots);
	Candidate.Telemetry.Add(TEXT("initial_semantic_nodes"), Inputs.InitialSemanticNodeCount);
	Candidate.Telemetry.Add(TEXT("initial_logical_wires"), Inputs.InitialLogicalWireCount);
	Candidate.Telemetry.Add(TEXT("geometry_node_records_remapped"), Candidate.Geometry.Nodes.Num());
	Candidate.Telemetry.Add(TEXT("geometry_pin_records_remapped"), Candidate.Geometry.Pins.Num());
}

[[nodiscard]]
const TCHAR* NativePlacementModeName(const FGraphFormattingStyle& EffectiveStyle)
{
	return EffectiveStyle.LayoutMode == EGraphFormatterK2LayoutMode::PreserveHumanLayout
			 ? TEXT("preserve authored human layout")
			 : TEXT("full graph reflow");
}

void DescribeNativePlacement(FBenchmarkCandidate& Candidate, const FGraphFormattingStyle& EffectiveStyle)
{
	Candidate.Configuration.Add(TEXT("layout"), TEXT("GraphFormatter semantic K2 placement"));
	Candidate.Configuration.Add(TEXT("placement_mode"), NativePlacementModeName(EffectiveStyle));
	Candidate.Configuration.Add(TEXT("placement_mode_source"), TEXT("resolved .graph-format"));
	Candidate.Configuration.Add(TEXT("effective_style_valid"), EffectiveStyle.bIsValid ? TEXT("true") : TEXT("false"));
	Candidate.NumericConfiguration.Add(TEXT("column_gap"), EffectiveStyle.ColumnGap);
	Candidate.NumericConfiguration.Add(TEXT("data_node_gap_cells"), EffectiveStyle.DataNodeGapCells);
	Candidate.NumericConfiguration.Add(TEXT("event_group_grid_cells"), EffectiveStyle.EventGroupGridCells);
}

void DescribeGraphFormatterConfiguration(FBenchmarkCandidate& Candidate, const FGraphFormattingStyle& EffectiveStyle)
{
	DescribeNativePlacement(Candidate, EffectiveStyle);
	Candidate.Configuration.Add(TEXT("router"), TEXT("GraphFormatter conservative native router"));
}

void DescribeBlueprintAutoLayoutConfiguration(FBenchmarkCandidate& Candidate, const UFormatterSettings& Settings)
{
	Candidate.Configuration.Add(TEXT("layout"), TEXT("Blueprint Auto Layout 0.6.9 layered engine"));
	Candidate.Configuration.Add(TEXT("placement_mode"), TEXT("full graph reflow"));
	Candidate.Configuration.Add(TEXT("pin_geometry"), TEXT("captured source pin offsets with upstream ordinal fallback"));
	Candidate.Configuration.Add(TEXT("router"), TEXT("upstream long-edge materialization plus obstacle reroute pass"));
	Candidate.NumericConfiguration.Add(
		TEXT("layered_rank_spacing"), FMath::Max(Settings.K2HorizontalSpacing, Settings.K2LayoutCellSize)
	);
	Candidate.NumericConfiguration.Add(TEXT("layered_node_spacing"), Settings.K2LayoutCellSize);
	Candidate.NumericConfiguration.Add(TEXT("materialize_long_edges"), 1.0);
	Candidate.NumericConfiguration.Add(TEXT("run_obstacle_router"), 1.0);
}

void DescribeLibavoidConfiguration(FBenchmarkCandidate& Candidate, const FGraphFormattingStyle& EffectiveStyle)
{
	const FGraphFormatterAdaptagramsSettings LibavoidDefaults;
	DescribeNativePlacement(Candidate, EffectiveStyle);
	Candidate.Configuration.Add(
		TEXT("router"), TEXT("libavoid orthogonal proposals behind GraphFormatter defect and safety gates")
	);
	Candidate.Configuration.Add(
		TEXT("routing_scope"), TEXT("only direct wires with backward, obstruction, or crossing defects")
	);
	Candidate.NumericConfiguration.Add(TEXT("libavoid_segment_penalty"), LibavoidDefaults.SegmentPenalty);
	Candidate.NumericConfiguration.Add(TEXT("libavoid_crossing_penalty"), LibavoidDefaults.CrossingPenalty);
	Candidate.NumericConfiguration.Add(TEXT("libavoid_shared_path_penalty"), LibavoidDefaults.SharedPathPenalty);
	Candidate.NumericConfiguration.Add(TEXT("libavoid_port_direction_penalty"), LibavoidDefaults.PortDirectionPenalty);
	Candidate.NumericConfiguration.Add(TEXT("libavoid_reverse_direction_penalty"), LibavoidDefaults.ReverseDirectionPenalty);
}

void DescribeElkConfiguration(FBenchmarkCandidate& Candidate)
{
	Candidate.Configuration.Add(TEXT("layout"), TEXT("elkjs 0.12.0 ELK Layered"));
	Candidate.Configuration.Add(TEXT("placement_mode"), TEXT("full directed graph reflow"));
	Candidate.Configuration.Add(TEXT("ports"), TEXT("fixed-position WEST/EAST ports from captured pin offsets"));
	Candidate.Configuration.Add(TEXT("router"), TEXT("ELK orthogonal sections materialized as transient K2 reroute nodes"));
	Candidate.Configuration.Add(TEXT("stability"), TEXT("source Y/X model order used as a crossing-minimization preference"));
	Candidate.Configuration.Add(TEXT("runtime"), TEXT("unmodified EPL-2.0 elkjs bundle in an external Node.js process"));
	Candidate.NumericConfiguration.Add(TEXT("elk_execution_edge_priority"), 1000.0);
	Candidate.NumericConfiguration.Add(TEXT("elk_data_edge_priority"), 1.0);
	Candidate.NumericConfiguration.Add(TEXT("elk_thoroughness"), 20.0);
	Candidate.NumericConfiguration.Add(TEXT("elk_separate_connected_components"), 0.0);
}

void DescribeCandidateConfiguration(FBenchmarkCandidate& Candidate, const FCandidateDescriptionInputs& Inputs)
{
	DescribeSharedConfiguration(Candidate, Inputs);
	switch (Candidate.Backend)
	{
		case EFormatterBackend::GraphFormatter:
			DescribeGraphFormatterConfiguration(Candidate, Inputs.EffectiveStyle);
			break;
		case EFormatterBackend::BlueprintAutoLayout:
			DescribeBlueprintAutoLayoutConfiguration(Candidate, Inputs.Settings);
			break;
		case EFormatterBackend::GraphFormatterLibavoid:
			DescribeLibavoidConfiguration(Candidate, Inputs.EffectiveStyle);
			break;
		case EFormatterBackend::ElkLayered:
			DescribeElkConfiguration(Candidate);
			break;
	}
}

void RunGraphFormatterCandidate(FBenchmarkCandidate& Candidate, const UFormatterSettings& Settings, const EFormatterBackend Backend)
{
	const bool bUsesLibavoid = Backend == EFormatterBackend::GraphFormatterLibavoid;
	UEdGraph* Graph = Candidate.Graph;
	const TOptional<TSet<UEdGraphNode*>> Scope = Graph != nullptr ? BenchmarkScope(*Graph)
																  : TOptional<TSet<UEdGraphNode*>>();
	if (Graph == nullptr || !Scope.IsSet())
	{
		Candidate.bUnsupportedInput = Graph != nullptr;
		Candidate.Diagnostics.Add(TEXT("The graph is not a supported K2 graph with at least two semantic nodes."));
		return;
	}
	const K2::FK2FormatResult FormatResult = K2::FK2GraphFormatter::Format(
		*Graph, Candidate.Geometry, *Scope, bUsesLibavoid ? K2::EK2WireRouting::Keep : K2::EK2WireRouting::Route
	);
	Candidate.Telemetry.Add(TEXT("nodes_moved"), FormatResult.MovedNodeCount);
	Candidate.Telemetry.Add(TEXT("comments_resized"), FormatResult.ResizedCommentCount);
	Candidate.Telemetry.Add(TEXT("native_routes_created"), FormatResult.RoutedWireCount);
	Candidate.Telemetry.Add(TEXT("native_knots_created"), FormatResult.CreatedKnotCount);
	Candidate.Telemetry.Add(TEXT("native_routes_skipped"), FormatResult.SkippedRerouteWireCount);
	Candidate.Diagnostics.Append(FormatResult.Diagnostics);
	if (!FormatResult.Message.IsEmpty()) { Candidate.Diagnostics.Add(FormatResult.Message); }
	const bool bLayoutSucceeded = FormatResult.Status == K2::EK2FormatStatus::Formatted
							   || FormatResult.Status == K2::EK2FormatStatus::NoChanges;
	if (!bLayoutSucceeded)
	{
		Candidate.bUnsupportedInput = FormatResult.Status == K2::EK2FormatStatus::UnsupportedGraph;
		return;
	}
	if (bUsesLibavoid)
	{
		const FLibavoidOutcome Outcome = ApplyLibavoidRouting(Candidate, Settings);
		Candidate.Diagnostics.Append(Outcome.Routes.Diagnostics);
		if (Outcome.Backend == ELibavoidBackendState::Failed || Outcome.Routes.HasFatalError()) { return; }
	}
	Candidate.bSucceeded = true;
}

void RunBlueprintAutoLayoutCandidate(FBenchmarkCandidate& Candidate, const UFormatterSettings& Settings)
{
	if (Candidate.Graph == nullptr) { return; }
	FBlueprintLayoutConfig Config;
	ConfigureBlueprintAutoLayout(Config, Settings, Candidate.Geometry);
	const FIntPoint Anchor = FindLayoutAnchor(*Candidate.Graph);
	FBlueprintAutoLayout Layout(Config);
	const int32 PositionedNodes = Layout.LayoutAndRouteGraph(Candidate.Graph, Anchor.X, Anchor.Y);
	const bool bUnsupportedInput = PositionedNodes == 0 && Layout.HadNoExecutionRoots();
	Candidate.bSucceeded = PositionedNodes > 0;
	Candidate.bUnsupportedInput = bUnsupportedInput;
	Candidate.Telemetry.Add(TEXT("nodes_positioned"), PositionedNodes);
	Candidate.Telemetry.Add(TEXT("unsupported_input"), bUnsupportedInput ? 1.0 : 0.0);
	Candidate.Telemetry.Add(TEXT("measured_pin_offsets_available"), Candidate.Geometry.Pins.Num());
	Candidate.Diagnostics.Add(
		bUnsupportedInput
			? FString(TEXT("Blueprint Auto Layout does not support this input: the graph has no execution root."))
			: FString::Printf(TEXT("Blueprint Auto Layout positioned %d nodes."), PositionedNodes)
	);
}

void RunElkLayeredCandidate(FBenchmarkCandidate& Candidate, const UFormatterSettings& Settings, const FString& ArtifactDirectory)
{
	if (Candidate.Graph == nullptr) { return; }
	const FElkLayoutResult Layout = RunElkLayeredLayout(*Candidate.Graph, Candidate.Geometry, Settings, ArtifactDirectory);
	Candidate.bSucceeded = Layout.bSucceeded;
	Candidate.Configuration.Add(TEXT("node_executable"), Layout.NodeExecutable);
	Candidate.Telemetry.Add(TEXT("nodes_positioned"), Layout.PositionedNodes);
	Candidate.Telemetry.Add(TEXT("ports_submitted"), Layout.SubmittedPorts);
	Candidate.Telemetry.Add(TEXT("measured_port_offsets_used"), Layout.MeasuredPorts);
	Candidate.Telemetry.Add(TEXT("edges_submitted"), Layout.SubmittedEdges);
	Candidate.Telemetry.Add(TEXT("elk_edges_with_routes"), Layout.EdgesWithRoutes);
	Candidate.Telemetry.Add(TEXT("elk_routes_materialized"), Layout.MaterializedRoutes);
	Candidate.Telemetry.Add(TEXT("elk_knots_created"), Layout.CreatedKnots);
	Candidate.Telemetry.Add(TEXT("elk_knot_limit_rejections"), Layout.KnotLimitRejections);
	Candidate.Diagnostics.Append(Layout.Diagnostics);
}

[[nodiscard]]
TSharedPtr<FJsonObject> MetricsToJson(const FGraphQualityMetrics& Metrics)
{
	TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetNumberField(TEXT("semantic_nodes"), Metrics.SemanticNodeCount);
	Json->SetNumberField(TEXT("reroute_nodes"), Metrics.RerouteNodeCount);
	Json->SetNumberField(TEXT("added_reroute_nodes"), Metrics.AddedRerouteNodeCount);
	Json->SetNumberField(TEXT("moved_semantic_nodes"), Metrics.MovedSemanticNodeCount);
	Json->SetNumberField(TEXT("moved_reroute_nodes"), Metrics.MovedRerouteNodeCount);
	Json->SetNumberField(TEXT("node_overlaps"), Metrics.NodeOverlapCount);
	Json->SetNumberField(TEXT("backward_exec_edges"), Metrics.BackwardExecutionEdgeCount);
	Json->SetNumberField(TEXT("backward_data_edges"), Metrics.BackwardDataEdgeCount);
	Json->SetNumberField(TEXT("non_straight_primary_exec_edges"), Metrics.NonStraightPrimaryExecutionEdgeCount);
	Json->SetNumberField(TEXT("exec_crossings"), Metrics.ExecutionCrossingCount);
	Json->SetNumberField(TEXT("data_crossings"), Metrics.DataCrossingCount);
	Json->SetNumberField(TEXT("wires_through_nodes"), Metrics.WireThroughNodeCount);
	Json->SetNumberField(TEXT("insufficient_exec_gaps"), Metrics.InsufficientExecutionGapCount);
	Json->SetNumberField(TEXT("off_grid_x"), Metrics.OffGridXCount);
	Json->SetNumberField(TEXT("off_grid_y"), Metrics.OffGridYCount);
	Json->SetNumberField(TEXT("logical_wires"), Metrics.LogicalWireCount);
	Json->SetNumberField(TEXT("bends"), Metrics.BendCount);
	Json->SetNumberField(TEXT("backward_data_distance"), Metrics.BackwardDataDistance);
	Json->SetNumberField(TEXT("primary_exec_vertical_error"), Metrics.PrimaryExecutionVerticalError);
	Json->SetNumberField(TEXT("rendered_wire_length"), Metrics.TotalRenderedWireLength);
	Json->SetNumberField(TEXT("drawing_area"), Metrics.DrawingArea);
	Json->SetNumberField(TEXT("total_node_movement"), Metrics.TotalNodeMovement);
	Json->SetNumberField(TEXT("maximum_node_movement"), Metrics.MaximumNodeMovement);
	Json->SetNumberField(TEXT("total_reroute_node_movement"), Metrics.TotalRerouteNodeMovement);
	Json->SetNumberField(TEXT("maximum_reroute_node_movement"), Metrics.MaximumRerouteNodeMovement);
	Json->SetNumberField(TEXT("composite_penalty"), Metrics.CompositePenalty);
	return Json;
}

[[nodiscard]]
const TCHAR* GeometryStatusName(const K2::EGraphGeometrySnapshotStatus Status) noexcept
{
	switch (Status)
	{
		case K2::EGraphGeometrySnapshotStatus::Ready:
			return TEXT("ready");
		case K2::EGraphGeometrySnapshotStatus::NeedsRetry:
			return TEXT("needs_retry");
		case K2::EGraphGeometrySnapshotStatus::InvalidInput:
			return TEXT("invalid_input");
	}
	return TEXT("unknown");
}

[[nodiscard]]
double CoverageRatio(const int32 Captured, const int32 Requested, const double WhenNothingRequested)
{ return Requested > 0 ? static_cast<double>(Captured) / Requested : WhenNothingRequested; }

struct FSizeSourceCounts
{
	int32 Slate = 0;
	int32 Desired = 0;
	int32 Persisted = 0;
	int32 Unavailable = 0;
};

[[nodiscard]]
FSizeSourceCounts CountSizeSources(const K2::FGraphGeometrySnapshot& Geometry)
{
	FSizeSourceCounts Counts;
	for (const TPair<const UEdGraphNode*, K2::FGraphNodeGeometrySnapshot>& Pair : Geometry.Nodes)
	{
		switch (Pair.Value.SizeSource)
		{
			case K2::EGraphNodeSizeSource::DetachedWidget:
			case K2::EGraphNodeSizeSource::SlateGeometry:
				++Counts.Slate;
				break;
			case K2::EGraphNodeSizeSource::DesiredSize:
				++Counts.Desired;
				break;
			case K2::EGraphNodeSizeSource::PersistedNode:
				++Counts.Persisted;
				break;
			case K2::EGraphNodeSizeSource::Unavailable:
				++Counts.Unavailable;
				break;
		}
	}
	return Counts;
}

void AddSizeSourceCounts(FJsonObject& Json, const FSizeSourceCounts& Counts)
{
	Json.SetNumberField(TEXT("slate_sized_nodes"), Counts.Slate);
	Json.SetNumberField(TEXT("desired_sized_nodes"), Counts.Desired);
	Json.SetNumberField(TEXT("persisted_sized_nodes"), Counts.Persisted);
	Json.SetNumberField(TEXT("unavailable_sized_nodes"), Counts.Unavailable);
}

[[nodiscard]]
TArray<TSharedPtr<FJsonValue>> StringsToJsonArray(const TArray<FString>& Values)
{
	TArray<TSharedPtr<FJsonValue>> JsonValues;
	JsonValues.Reserve(Values.Num());
	for (const FString& Value : Values)
	{
		JsonValues.Add(MakeShared<FJsonValueString>(Value));
	}
	return JsonValues;
}

[[nodiscard]]
TSharedPtr<FJsonObject> GeometryToJson(const K2::FGraphGeometrySnapshot& Geometry)
{
	TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("status"), GeometryStatusName(Geometry.Status));
	Json->SetNumberField(TEXT("requested_nodes"), Geometry.RequestedNodeCount);
	Json->SetNumberField(TEXT("node_records"), Geometry.Nodes.Num());
	Json->SetNumberField(TEXT("captured_node_bounds"), Geometry.CapturedNodeBoundsCount);
	Json->SetNumberField(
		TEXT("node_bounds_coverage"), CoverageRatio(Geometry.CapturedNodeBoundsCount, Geometry.RequestedNodeCount, 1.0)
	);
	Json->SetNumberField(TEXT("requested_visible_pins"), Geometry.RequestedVisiblePinCount);
	Json->SetNumberField(TEXT("captured_pin_anchors"), Geometry.CapturedPinCount);
	Json->SetNumberField(TEXT("pin_records"), Geometry.Pins.Num());
	Json->SetNumberField(
		TEXT("visible_pin_anchor_coverage"), CoverageRatio(Geometry.CapturedPinCount, Geometry.RequestedVisiblePinCount, 0.0)
	);
	Json->SetStringField(
		TEXT("pin_anchor_coverage_status"), Geometry.RequestedVisiblePinCount > 0 ? TEXT("measured") : TEXT("not_captured")
	);
	AddSizeSourceCounts(*Json, CountSizeSources(Geometry));
	TArray<FString> Diagnostics;
	for (const K2::FGraphGeometryDiagnostic& Diagnostic : Geometry.Diagnostics)
	{
		Diagnostics.Add(Diagnostic.ToString());
	}
	Json->SetArrayField(TEXT("diagnostics"), StringsToJsonArray(Diagnostics));
	return Json;
}

[[nodiscard]]
TSharedPtr<FJsonObject> StringMapToJson(const TMap<FString, FString>& Values)
{
	TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	TArray<FString> Keys;
	Values.GetKeys(Keys);
	Keys.Sort();
	for (const FString& Key : Keys)
	{
		Json->SetStringField(Key, Values.FindChecked(Key));
	}
	return Json;
}

[[nodiscard]]
TSharedPtr<FJsonObject> NumberMapToJson(const TMap<FString, double>& Values)
{
	TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	TArray<FString> Keys;
	Values.GetKeys(Keys);
	Keys.Sort();
	for (const FString& Key : Keys)
	{
		Json->SetNumberField(Key, Values.FindChecked(Key));
	}
	return Json;
}

[[nodiscard]]
TSharedPtr<FJsonObject> ScreenshotToJson(const FString& Filename, const FIntPoint Size)
{
	TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	const bool bCaptured = !Filename.IsEmpty() && Size.X > 0 && Size.Y > 0;
	Json->SetBoolField(TEXT("captured"), bCaptured);
	Json->SetStringField(TEXT("file"), Filename);
	Json->SetNumberField(TEXT("width"), Size.X);
	Json->SetNumberField(TEXT("height"), Size.Y);
	return Json;
}

[[nodiscard]]
TValueOrError<void, FString> SaveJson(const FString& Filename, const TSharedRef<FJsonObject>& Json)
{
	FString Serialized;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Serialized);
	if (!FJsonSerializer::Serialize(Json, Writer))
	{
		return MakeError(FString::Printf(TEXT("Could not serialize '%s'."), *Filename));
	}
	if (!FFileHelper::SaveStringToFile(Serialized, *Filename, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		return MakeError(FString::Printf(TEXT("Could not write '%s'."), *Filename));
	}
	return MakeValue();
}

[[nodiscard]]
TValueOrError<void, FString> InitializeCandidateCopy(
	FBenchmarkCandidate& Candidate,
	UBlueprint& SourceBlueprint,
	const UEdGraph& SourceGraph,
	const K2::FGraphGeometrySnapshot& SourceGeometry,
	const FString& ObjectSuffix
)
{
	Candidate.Blueprint =
		K2::DuplicateBlueprintKeepingName(SourceBlueprint, *FString::Printf(TEXT("Bakeoff_%s"), *ObjectSuffix));
	if (Candidate.Blueprint == nullptr)
	{
		return MakeError(FString::Printf(TEXT("Could not duplicate the Blueprint for %s."), *ObjectSuffix));
	}
	TValueOrError<UEdGraph*, FString> Found = K2::FindCopiedGraph(*Candidate.Blueprint, SourceBlueprint, SourceGraph);
	if (Found.HasError()) { return MakeError(FString::Printf(TEXT("%s copy: %s"), *ObjectSuffix, *Found.GetError())); }
	Candidate.Graph = Found.GetValue();
	Candidate.Graph->SetFlags(RF_Transient);
	Candidate.Geometry = SourceGeometry.RemapToGraph(SourceGraph, *Candidate.Graph);
	SeedMeasuredNodeSizes(*Candidate.Graph, Candidate.Geometry);
	return MakeValue();
}

constexpr EFormatterBackend AllBackends[] = {
	EFormatterBackend::GraphFormatter,
	EFormatterBackend::BlueprintAutoLayout,
	EFormatterBackend::GraphFormatterLibavoid,
	EFormatterBackend::ElkLayered,
};

void RandomizeBlindLabels(TArray<FBenchmarkCandidate>& Candidates, const FGuid& GraphGuid)
{
	const uint32 Seed = GetTypeHash(GraphGuid) ^ static_cast<uint32>(FDateTime::UtcNow().GetTicks());
	FRandomStream Random(static_cast<int32>(Seed));
	for (int32 Index = Candidates.Num() - 1; Index > 0; --Index)
	{
		const int32 SwapIndex = Random.RandRange(0, Index);
		Candidates.Swap(Index, SwapIndex);
	}
	for (int32 Index = 0; Index < Candidates.Num(); ++Index)
	{
		Candidates[Index].BlindLabel = FString::Chr(TEXT('A') + Index);
	}
}

[[nodiscard]]
const TCHAR* BackendObjectSuffix(const EFormatterBackend Backend) noexcept
{
	switch (Backend)
	{
		case EFormatterBackend::GraphFormatter:
			return TEXT("GraphFormatter");
		case EFormatterBackend::BlueprintAutoLayout:
			return TEXT("BlueprintAutoLayout");
		case EFormatterBackend::GraphFormatterLibavoid:
			return TEXT("Libavoid");
		case EFormatterBackend::ElkLayered:
			return TEXT("ElkLayered");
	}
	return TEXT("Unknown");
}

constexpr const TCHAR* ReadabilitySafetyDiagnosticPrefix = TEXT("[readability safety]");

struct FReadabilityGuard
{
	const TCHAR* Description;
	int32 FGraphQualityMetrics::* Count;
};

constexpr FReadabilityGuard ReadabilityGuards[] = {
	{ TEXT("node overlaps"),                    &FGraphQualityMetrics::NodeOverlapCount              },
	{ TEXT("wire/node intersections"),          &FGraphQualityMetrics::WireThroughNodeCount          },
	{ TEXT("backward execution edges"),         &FGraphQualityMetrics::BackwardExecutionEdgeCount    },
	{ TEXT("execution crossings"),              &FGraphQualityMetrics::ExecutionCrossingCount        },
	{ TEXT("sub-cell straight execution gaps"), &FGraphQualityMetrics::InsufficientExecutionGapCount },
};

[[nodiscard]]
TArray<FString> FindReadabilityRegressions(const FGraphQualityMetrics& Original, const FGraphQualityMetrics& Current)
{
	TArray<FString> Regressions;
	for (const FReadabilityGuard& Guard : ReadabilityGuards)
	{
		const int32 Before = Original.*Guard.Count;
		const int32 After = Current.*Guard.Count;
		if (After > Before) { Regressions.Add(FString::Printf(TEXT("%s %d -> %d"), Guard.Description, Before, After)); }
	}
	return Regressions;
}

void EvaluateReadabilitySafety(FBenchmarkCandidate& Candidate, const FGraphQualityMetrics& OriginalMetrics)
{
	Candidate.Diagnostics.RemoveAll([](const FString& Diagnostic)
									{ return Diagnostic.StartsWith(ReadabilitySafetyDiagnosticPrefix); });
	Candidate.bReadabilitySafetyPassed = true;
	if (!Candidate.bSucceeded || !Candidate.bTopologyPreserved) { return; }
	const TArray<FString> Regressions = FindReadabilityRegressions(OriginalMetrics, Candidate.Metrics);
	if (Regressions.IsEmpty()) { return; }

	Candidate.bReadabilitySafetyPassed = false;
	Candidate.Diagnostics.Add(
		FString::Printf(TEXT("%s INVALID: %s."), ReadabilitySafetyDiagnosticPrefix, *FString::Join(Regressions, TEXT(", ")))
	);
}

[[nodiscard]]
const TCHAR* BackendSummary(const EFormatterBackend Backend) noexcept
{
	switch (Backend)
	{
		case EFormatterBackend::GraphFormatter:
			return TEXT("Current GraphFormatter semantic placement and native reroute pass.");
		case EFormatterBackend::BlueprintAutoLayout:
			return TEXT("Independent MIT layered Blueprint formatter and its own reroute pass.");
		case EFormatterBackend::GraphFormatterLibavoid:
			return TEXT("Our semantic placement with external object-avoiding orthogonal routing.");
		case EFormatterBackend::ElkLayered:
			return TEXT("Independent ELK Layered placement with fixed ports and orthogonal edge sections.");
	}
	return TEXT("Unknown formatter.");
}

struct FRunSource
{
	UBlueprint& Blueprint;
	UEdGraph& Graph;
	const K2::FGraphGeometrySnapshot& Geometry;
	FGraphBenchmarkBaseline Baseline;
	TArray<FString> Topology;
	ERunManifest Manifest;
};

[[nodiscard]]
TValueOrError<void, FString> ValidateRunSource(UEdGraph& SourceGraph, const K2::FGraphGeometrySnapshot& SourceGeometry)
{
	if (!BenchmarkScope(SourceGraph).IsSet())
	{
		return MakeError(TEXT("The active graph is not a supported K2 graph with at least two semantic nodes."));
	}
	if (!SourceGeometry.IsReady()) { return MakeError(TEXT("The source geometry snapshot is not ready.")); }
	return MakeValue();
}

[[nodiscard]]
TSharedRef<FGraphFormatterBenchmarkRun> MakeEmptyRun(const FRunSource& Source, const int32 CellSize)
{
	const TSharedRef<FGraphFormatterBenchmarkRun> Run = MakeShared<FGraphFormatterBenchmarkRun>();
	Run->RunId = FDateTime::UtcNow().ToString(TEXT("%Y%m%d-%H%M%S")) + TEXT("-")
			   + FGuid::NewGuid().ToString(EGuidFormats::Short);
	Run->SourceAssetPath = Source.Blueprint.GetPathName();
	Run->SourceGraphName = Source.Graph.GetName();
	Run->ReportDirectory = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("GraphFormatter"), TEXT("Bakeoff"), Run->RunId);
	Run->CellSize = CellSize;
	return Run;
}

[[nodiscard]]
TValueOrError<void, FString> AddOriginalCopy(
	FGraphFormatterBenchmarkRun& Run, const FRunSource& Source, const UFormatterSettings& Settings
)
{
	FBenchmarkCandidate Original;
	TValueOrError<void, FString> Copied =
		InitializeCandidateCopy(Original, Source.Blueprint, Source.Graph, Source.Geometry, TEXT("Original"));
	if (Copied.HasError()) { return Copied; }
	Run.OriginalBlueprint = Original.Blueprint;
	Run.OriginalGraph = Original.Graph;
	Run.OriginalGeometry = MoveTemp(Original.Geometry);
	Run.OriginalMetrics =
		MeasureGraphQuality(*Run.OriginalGraph, Run.OriginalGeometry, Source.Baseline, Settings.K2LayoutCellSize);
	return MakeValue();
}

void RunBackend(
	FBenchmarkCandidate& Candidate, const UFormatterSettings& Settings, const FRunSource& Source, const FString& ReportDirectory
)
{
	if (Candidate.Backend == EFormatterBackend::BlueprintAutoLayout)
	{
		RunBlueprintAutoLayoutCandidate(Candidate, Settings);
	}
	else if (Candidate.Backend == EFormatterBackend::ElkLayered)
	{
		RunElkLayeredCandidate(Candidate, Settings, Source.Manifest == ERunManifest::Write ? ReportDirectory : FString());
	}
	else
	{
		RunGraphFormatterCandidate(Candidate, Settings, Candidate.Backend);
	}
}

void JudgeCandidate(
	FBenchmarkCandidate& Candidate,
	const FRunSource& Source,
	const FGraphFormatterBenchmarkRun& Run,
	const UFormatterSettings& Settings
)
{
	Candidate.bTopologyPreserved = CaptureLogicalTopology(*Candidate.Graph) == Source.Topology;
	if (!Candidate.bTopologyPreserved)
	{
		Candidate.bSucceeded = false;
		Candidate.Diagnostics.Add(TEXT("Logical pin topology changed; this candidate is invalid."));
	}
	Candidate.Metrics =
		MeasureGraphQuality(*Candidate.Graph, Candidate.Geometry, Source.Baseline, Settings.K2LayoutCellSize);
	Candidate.LayoutChange = DetectLayoutChange(*Run.OriginalGraph, *Candidate.Graph);
	EvaluateReadabilitySafety(Candidate, Run.OriginalMetrics);
}

[[nodiscard]]
TValueOrError<void, FString> AddCandidate(
	FGraphFormatterBenchmarkRun& Run,
	const EFormatterBackend Backend,
	const FRunSource& Source,
	const FGraphFormattingStyle& Style,
	const UFormatterSettings& Settings
)
{
	FBenchmarkCandidate& Candidate = Run.Candidates.AddDefaulted_GetRef();
	Candidate.Backend = Backend;
	Candidate.DisplayName = DescribeBackend(Backend);
	Candidate.Description = BackendSummary(Backend);
	TValueOrError<void, FString> Copied =
		InitializeCandidateCopy(Candidate, Source.Blueprint, Source.Graph, Source.Geometry, BackendObjectSuffix(Backend));
	if (Copied.HasError()) { return Copied; }
	DescribeCandidateConfiguration(
		Candidate,
		FCandidateDescriptionInputs{ Style, Settings, Run.OriginalMetrics.SemanticNodeCount, Source.Topology.Num() }
	);
	const FGraphFormattingStyle::FScopedStyleSource StyleSource(*Candidate.Graph, Source.Graph);
	const double StartTime = FPlatformTime::Seconds();
	RunBackend(Candidate, Settings, Source, Run.ReportDirectory);
	Candidate.DurationMilliseconds = (FPlatformTime::Seconds() - StartTime) * 1000.0;
	JudgeCandidate(Candidate, Source, Run, Settings);
	return MakeValue();
}

[[nodiscard]]
FBenchmarkRunOrError BuildCandidates(const FRunSource& Source, const FGraphFormattingStyle& Style, const UFormatterSettings& Settings)
{
	const K2::FScopedIsolatedUndoBuffer UndoIsolation;
	if (UndoIsolation.GetIsolation() == K2::EUndoIsolation::Unavailable)
	{
		return MakeError(TEXT("Compare needs an idle editor Undo history. Finish the current edit and retry."));
	}
	const TSharedRef<FGraphFormatterBenchmarkRun> Run = MakeEmptyRun(Source, Style.CellSize);
	TValueOrError<void, FString> Step = AddOriginalCopy(*Run, Source, Settings);
	if (Step.HasError()) { return MakeError(Step.StealError()); }
	for (const EFormatterBackend Backend : AllBackends)
	{
		Step = AddCandidate(*Run, Backend, Source, Style, Settings);
		if (Step.HasError()) { return MakeError(Step.StealError()); }
	}
	RandomizeBlindLabels(Run->Candidates, Source.Graph.GraphGuid);
	return MakeValue(Run);
}

[[nodiscard]]
FBenchmarkRunOrError BuildRun(
	UBlueprint& SourceBlueprint, UEdGraph& SourceGraph, const K2::FGraphGeometrySnapshot& SourceGeometry, const ERunManifest Manifest
)
{
	TValueOrError<void, FString> Valid = ValidateRunSource(SourceGraph, SourceGeometry);
	if (Valid.HasError()) { return MakeError(Valid.StealError()); }
	const FRunSource Source{
		SourceBlueprint, SourceGraph, SourceGeometry, CaptureBaseline(SourceGraph), CaptureLogicalTopology(SourceGraph),
		Manifest
	};
	const FGraphFormattingStyle Style = FGraphFormattingStyle::LoadForGraph(SourceGraph);
	const TStrongObjectPtr<UFormatterSettings> StyleSettings(
		NewObject<UFormatterSettings>(GetTransientPackage(), NAME_None, RF_Transient)
	);
	Style.ApplyTo(*StyleSettings);
	const UFormatterSettings& Settings = *StyleSettings.Get();
	FBenchmarkRunOrError Built = BuildCandidates(Source, Style, Settings);
	if (Built.HasError() || Manifest == ERunManifest::Skip) { return Built; }
	TValueOrError<void, FString> Saved = Built.GetValue()->SaveManifest();
	if (Saved.HasError()) { return MakeError(Saved.StealError()); }
	return Built;
}

[[nodiscard]]
TSharedPtr<FJsonObject> CandidateToJson(const FBenchmarkCandidate& Candidate)
{
	TSharedPtr<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("blind_label"), Candidate.BlindLabel);
	Json->SetStringField(TEXT("backend_id"), BackendStableId(Candidate.Backend));
	Json->SetStringField(TEXT("backend"), DescribeBackend(Candidate.Backend));
	Json->SetBoolField(TEXT("succeeded"), Candidate.bSucceeded);
	Json->SetBoolField(TEXT("topology_preserved"), Candidate.bTopologyPreserved);
	Json->SetBoolField(TEXT("readability_safety_passed"), Candidate.bReadabilitySafetyPassed);
	Json->SetBoolField(TEXT("valid"), Candidate.IsValid());
	Json->SetBoolField(TEXT("layout_changed"), Candidate.LayoutChange == ELayoutChange::Changed);
	Json->SetStringField(TEXT("outcome"), CandidateOutcomeStableId(Candidate.GetOutcome()));
	Json->SetNumberField(TEXT("duration_ms"), Candidate.DurationMilliseconds);
	Json->SetObjectField(TEXT("metrics"), MetricsToJson(Candidate.Metrics));
	Json->SetObjectField(TEXT("geometry"), GeometryToJson(Candidate.Geometry));
	Json->SetObjectField(TEXT("configuration"), StringMapToJson(Candidate.Configuration));
	Json->SetObjectField(TEXT("numeric_configuration"), NumberMapToJson(Candidate.NumericConfiguration));
	Json->SetObjectField(TEXT("telemetry"), NumberMapToJson(Candidate.Telemetry));
	Json->SetObjectField(TEXT("screenshot"), ScreenshotToJson(Candidate.ScreenshotFilename, Candidate.ScreenshotSize));
	Json->SetArrayField(TEXT("diagnostics"), StringsToJsonArray(Candidate.Diagnostics));
	return Json;
}

struct FComparisonGeometryCounts
{
	int32 MeasurableNodes = 0;
	int32 MeasuredNodes = 0;
	int32 SlateSizedNodes = 0;
	int32 LinkedPins = 0;
	int32 UnanchoredLinkedPins = 0;
};

enum class EComparisonGeometry : uint8
{
	Ready,
	Incomplete,
};

void CountLinkedPinAnchors(const UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry, FComparisonGeometryCounts& Counts)
{
	// WHY: ResolvePinAnchor places knot pins at the knot centre, and detached capture records no knot pin anchors.
	if (Node.IsA<UK2Node_Knot>()) { return; }
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || Pin->bHidden || Pin->LinkedTo.IsEmpty()) { continue; }
		++Counts.LinkedPins;
		Counts.UnanchoredLinkedPins += Geometry.FindPin(Pin) == nullptr ? 1 : 0;
	}
}

void CountComparisonNode(const UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry, FComparisonGeometryCounts& Counts)
{
	++Counts.MeasurableNodes;
	if (const K2::FGraphNodeGeometrySnapshot* NodeGeometry = Geometry.FindNode(&Node))
	{
		const K2::EGraphNodeSizeSource SizeSource = NodeGeometry->SizeSource;
		Counts.MeasuredNodes += NodeGeometry->HasBounds() ? 1 : 0;
		Counts.SlateSizedNodes += SizeSource == K2::EGraphNodeSizeSource::SlateGeometry
									   || SizeSource == K2::EGraphNodeSizeSource::DetachedWidget
									? 1
									: 0;
	}
	CountLinkedPinAnchors(Node, Geometry, Counts);
}

[[nodiscard]]
FComparisonGeometryCounts CountComparisonGeometry(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry)
{
	FComparisonGeometryCounts Counts;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>()) { CountComparisonNode(*Node, Geometry, Counts); }
	}
	return Counts;
}

[[nodiscard]]
EComparisonGeometry JudgeComparisonGeometry(const FComparisonGeometryCounts& Counts, const K2::FGraphGeometrySnapshot& Geometry)
{
	const bool bReady = Geometry.IsReady() && Counts.MeasuredNodes == Counts.MeasurableNodes
					 && Counts.SlateSizedNodes > 0 && Counts.UnanchoredLinkedPins == 0;
	return bReady ? EComparisonGeometry::Ready : EComparisonGeometry::Incomplete;
}

void OpenRunWindow(const TSharedPtr<FGraphFormatterBenchmarkRun>& Run)
{
	const TSharedRef<SWindow> Window =
		SNew(SWindow)
			.Title(FText::FromString(FString::Printf(TEXT("Graph Formatter Bakeoff - %s"), *Run->SourceGraphName)))
			.ClientSize(FVector2D(BenchmarkWindowWidth, BenchmarkWindowHeight))
			.SizingRule(ESizingRule::UserSized)
			.SupportsMaximize(true)
			.SupportsMinimize(true);
	Window->SetContent(SNew(SGraphFormatterBenchmark).Run(Run));
	FSlateApplication::Get().AddWindow(Window);
}
} // namespace BenchmarkPrivate

using namespace BenchmarkPrivate;

const TCHAR* DescribeBackend(const EFormatterBackend Backend) noexcept
{
	switch (Backend)
	{
		case EFormatterBackend::GraphFormatter:
			return TEXT("GraphFormatter semantic layout + native router");
		case EFormatterBackend::BlueprintAutoLayout:
			return TEXT("Blueprint Auto Layout 0.6.9 layered layout + router");
		case EFormatterBackend::GraphFormatterLibavoid:
			return TEXT("GraphFormatter semantic layout + Adaptagrams/libavoid router");
		case EFormatterBackend::ElkLayered:
			return TEXT("elkjs 0.12.0 ELK Layered + orthogonal router");
	}
	return TEXT("Unknown formatter");
}

ELayoutChange DetectLayoutChange(const UEdGraph& Original, const UEdGraph& Candidate)
{
	return CaptureLayoutState(Original) == CaptureLayoutState(Candidate) ? ELayoutChange::Unchanged
																		 : ELayoutChange::Changed;
}

const TCHAR* DescribeCandidateOutcome(const EBenchmarkCandidateOutcome Outcome) noexcept
{
	switch (Outcome)
	{
		case EBenchmarkCandidateOutcome::ValidLayoutChange:
			return TEXT("valid layout change");
		case EBenchmarkCandidateOutcome::SafeNoOp:
			return TEXT("SAFE NO-OP");
		case EBenchmarkCandidateOutcome::Invalid:
			return TEXT("INVALID");
		case EBenchmarkCandidateOutcome::Unsupported:
			return TEXT("UNSUPPORTED");
	}
	return TEXT("unknown outcome");
}

namespace
{
[[nodiscard]]
const TCHAR* DescribeSnapshotStatus(const K2::EGraphGeometrySnapshotStatus Status) noexcept
{
	switch (Status)
	{
		case K2::EGraphGeometrySnapshotStatus::Ready:
			return TEXT("ready");
		case K2::EGraphGeometrySnapshotStatus::NeedsRetry:
			return TEXT("waiting for Slate geometry");
		case K2::EGraphGeometrySnapshotStatus::InvalidInput:
			return TEXT("invalid input");
	}
	return TEXT("unknown");
}
} // namespace

TValueOrError<void, FString> FGraphFormatterBenchmark::ValidateGeometryForComparison(
	const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry
)
{
	const FComparisonGeometryCounts Counts = CountComparisonGeometry(Graph, Geometry);
	if (JudgeComparisonGeometry(Counts, Geometry) == EComparisonGeometry::Ready) { return MakeValue(); }
	return MakeError(
		FString::Printf(
			TEXT(
				"Benchmark geometry is not ready (snapshot %s): %d/%d graph nodes have bounds, %d use current Slate "
				"tick "
				"geometry, and %d of %d linked pins have no captured anchor. Wait for one editor frame and retry."
			),
			DescribeSnapshotStatus(Geometry.Status),
			Counts.MeasuredNodes,
			Counts.MeasurableNodes,
			Counts.SlateSizedNodes,
			Counts.UnanchoredLinkedPins,
			Counts.LinkedPins
		)
	);
}

void FGraphFormatterBenchmarkRun::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(OriginalBlueprint);
	for (FBenchmarkCandidate& Candidate : Candidates)
	{
		Collector.AddReferencedObject(Candidate.Blueprint);
	}
}

FString FGraphFormatterBenchmarkRun::GetReferencerName() const { return TEXT("FGraphFormatterBenchmarkRun"); }

TValueOrError<void, FString> FGraphFormatterBenchmarkRun::RefreshRenderedResults(
	const TConstArrayView<TSharedPtr<SGraphEditor>> GraphEditors
)
{
	const int32 ExpectedPaneCount = Candidates.Num() + 1;
	if (OriginalGraph == nullptr || Candidates.IsEmpty() || GraphEditors.Num() != ExpectedPaneCount)
	{
		return MakeError(
			FString::Printf(TEXT("The benchmark needs one original and %d rendered candidate graph panes."), Candidates.Num())
		);
	}

	TArray<K2::FGraphGeometrySnapshot> RenderedGeometry;
	RenderedGeometry.Reserve(GraphEditors.Num());
	for (int32 Index = 0; Index < GraphEditors.Num(); ++Index)
	{
		const TSharedPtr<SGraphEditor>& Editor = GraphEditors[Index];
		SGraphPanel* Panel = Editor.IsValid() ? Editor->GetGraphPanel() : nullptr;
		UEdGraph* Graph = Index == 0 ? OriginalGraph : Candidates[Index - 1].Graph;
		if (Panel == nullptr || Graph == nullptr)
		{
			return MakeError(FString::Printf(TEXT("Benchmark pane %d is unavailable."), Index + 1));
		}
		K2::FGraphGeometrySnapshot Geometry = K2::FGraphGeometrySnapshot::Capture(*Panel);
		TValueOrError<void, FString> Valid = FGraphFormatterBenchmark::ValidateGeometryForComparison(*Graph, Geometry);
		if (Valid.HasError())
		{
			return MakeError(FString::Printf(TEXT("Benchmark pane %d: %s"), Index + 1, *Valid.GetError()));
		}
		RenderedGeometry.Add(MoveTemp(Geometry));
	}

	OriginalGeometry = MoveTemp(RenderedGeometry[0]);
	const FGraphBenchmarkBaseline Baseline = CaptureBaseline(*OriginalGraph);
	OriginalMetrics = MeasureGraphQuality(*OriginalGraph, OriginalGeometry, Baseline, CellSize);
	for (int32 Index = 0; Index < Candidates.Num(); ++Index)
	{
		FBenchmarkCandidate& Candidate = Candidates[Index];
		Candidate.Geometry = MoveTemp(RenderedGeometry[Index + 1]);
		Candidate.Metrics = MeasureGraphQuality(*Candidate.Graph, Candidate.Geometry, Baseline, CellSize);
		EvaluateReadabilitySafety(Candidate, OriginalMetrics);
	}
	return MakeValue();
}

TValueOrError<void, FString> FGraphFormatterBenchmarkRun::SaveManifest() const
{
	IFileManager::Get().MakeDirectory(*ReportDirectory, true);
	const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("schema"), TEXT("graph-formatter-bakeoff-v5"));
	Json->SetStringField(TEXT("metric_model"), TEXT("blueprint-readability-v3"));
	Json->SetStringField(TEXT("run_id"), RunId);
	Json->SetStringField(TEXT("source_asset"), SourceAssetPath);
	Json->SetStringField(TEXT("source_graph"), SourceGraphName);
	Json->SetBoolField(TEXT("source_modified"), false);
	Json->SetArrayField(
		TEXT("metric_notes"),
		{
			MakeShared<FJsonValueString>(TEXT("wires_through_nodes counts wire/node intersection pairs, not unique wires")),
			MakeShared<FJsonValueString>(TEXT("added reroute nodes are penalized relative to the original graph")),
			MakeShared<FJsonValueString>(TEXT("the composite penalty is diagnostic; blinded human judgment is primary")),
		}
	);
	Json->SetObjectField(TEXT("original_metrics"), MetricsToJson(OriginalMetrics));
	Json->SetObjectField(TEXT("source_geometry"), GeometryToJson(OriginalGeometry));
	Json->SetObjectField(TEXT("original_screenshot"), ScreenshotToJson(OriginalScreenshotFilename, OriginalScreenshotSize));
	Json->SetArrayField(TEXT("diagnostics"), StringsToJsonArray(Diagnostics));
	TArray<TSharedPtr<FJsonValue>> CandidateValues;
	for (const FBenchmarkCandidate& Candidate : Candidates)
	{
		CandidateValues.Add(MakeShared<FJsonValueObject>(CandidateToJson(Candidate)));
	}
	Json->SetArrayField(TEXT("candidates"), CandidateValues);
	return SaveJson(FPaths::Combine(ReportDirectory, TEXT("run.json")), Json);
}

TValueOrError<void, FString> FGraphFormatterBenchmarkRun::SaveBallot(
	const TMap<FString, TSet<FString>>& Choices, const EBallotMapping Mapping
) const
{
	IFileManager::Get().MakeDirectory(*ReportDirectory, true);
	const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("schema"), TEXT("graph-formatter-ballot-v2"));
	Json->SetStringField(TEXT("run_id"), RunId);
	Json->SetStringField(TEXT("source_asset"), SourceAssetPath);
	Json->SetStringField(TEXT("source_graph"), SourceGraphName);
	Json->SetBoolField(TEXT("mapping_revealed_before_save"), Mapping == EBallotMapping::Revealed);
	Json->SetStringField(TEXT("saved_utc"), FDateTime::UtcNow().ToIso8601());
	const TSharedPtr<FJsonObject> ChoiceJson = MakeShared<FJsonObject>();
	const TSharedPtr<FJsonObject> ResolvedChoiceJson = MakeShared<FJsonObject>();
	TArray<FString> SortedCriteria;
	Choices.GenerateKeyArray(SortedCriteria);
	SortedCriteria.Sort();
	for (const FString& Criterion : SortedCriteria)
	{
		const TSet<FString>* Selected = Choices.Find(Criterion);
		if (Selected == nullptr) { continue; }
		TArray<FString> SortedChoices = Selected->Array();
		SortedChoices.Sort();
		TArray<TSharedPtr<FJsonValue>> ChoiceValues;
		TArray<TSharedPtr<FJsonValue>> ResolvedChoiceValues;
		for (const FString& Choice : SortedChoices)
		{
			ChoiceValues.Add(MakeShared<FJsonValueString>(Choice));
			const FBenchmarkCandidate* Candidate = Candidates.FindByPredicate([&Choice](const FBenchmarkCandidate& Value)
																			  { return Value.BlindLabel == Choice; });
			ResolvedChoiceValues.Add(
				MakeShared<FJsonValueString>(Candidate != nullptr ? BackendStableId(Candidate->Backend) : TEXT("unknown"))
			);
		}
		ChoiceJson->SetArrayField(Criterion, ChoiceValues);
		ResolvedChoiceJson->SetArrayField(Criterion, ResolvedChoiceValues);
	}
	Json->SetObjectField(TEXT("choices"), ChoiceJson);
	Json->SetObjectField(TEXT("resolved_choices"), ResolvedChoiceJson);
	return SaveJson(FPaths::Combine(ReportDirectory, TEXT("ballot.json")), Json);
}

FBenchmarkRunOrError FGraphFormatterBenchmark::CreateRun(SGraphEditor& SourceEditor, UObject& ContextObject)
{
	UEdGraph* SourceGraph = SourceEditor.GetCurrentGraph();
	UBlueprint* SourceBlueprint = Cast<UBlueprint>(&ContextObject);
	if (SourceBlueprint == nullptr && SourceGraph != nullptr)
	{
		SourceBlueprint = SourceGraph->GetTypedOuter<UBlueprint>();
	}
	if (SourceGraph == nullptr || SourceBlueprint == nullptr)
	{
		return MakeError(TEXT("The active editor is not showing a Blueprint-owned graph."));
	}
	if (!BenchmarkScope(*SourceGraph).IsSet())
	{
		return MakeError(TEXT("The active graph is not a supported K2 graph with at least two semantic nodes."));
	}
	SGraphPanel* SourcePanel = SourceEditor.GetGraphPanel();
	if (SourcePanel == nullptr) { return MakeError(TEXT("The active graph panel is unavailable.")); }
	const K2::FGraphGeometrySnapshot SourceGeometry = K2::FGraphGeometrySnapshot::Capture(*SourcePanel);
	TValueOrError<void, FString> Valid = ValidateGeometryForComparison(*SourceGraph, SourceGeometry);
	if (Valid.HasError()) { return MakeError(Valid.StealError()); }
	return BuildRun(*SourceBlueprint, *SourceGraph, SourceGeometry, ERunManifest::Write);
}

FBenchmarkRunOrError FGraphFormatterBenchmark::CreateHeadlessRun(
	UBlueprint& SourceBlueprint, UEdGraph& SourceGraph, const K2::FGraphGeometrySnapshot& SourceGeometry
)
{ return BuildRun(SourceBlueprint, SourceGraph, SourceGeometry, ERunManifest::Skip); }

namespace BenchmarkPrivate
{
[[nodiscard]]
bool IsGeometryNotReady(const FString& Error)
{ return Error.StartsWith(TEXT("Benchmark geometry")); }

constexpr int32 MaximumGeometryRetries = 2;

struct FOpenRetry
{
	TWeakPtr<SGraphEditor> Editor;
	TWeakObjectPtr<UObject> Context;
	TSharedRef<FDelegateHandle> Handle = MakeShared<FDelegateHandle>();
	int32 Attempts = 0;
};

void StopRetry(const FOpenRetry& Retry) { FSlateApplication::Get().OnPostTick().Remove(*Retry.Handle); }

void RetryOpen(const TSharedRef<FOpenRetry>& Retry)
{
	const TSharedPtr<SGraphEditor> Editor = Retry->Editor.Pin();
	UObject* Context = Retry->Context.Get();
	if (!Editor.IsValid() || Context == nullptr)
	{
		StopRetry(*Retry);
		return;
	}
	++Retry->Attempts;
	FBenchmarkRunOrError Run = FGraphFormatterBenchmark::CreateRun(*Editor, *Context);
	if (Run.HasValue())
	{
		StopRetry(*Retry);
		OpenRunWindow(Run.GetValue());
		return;
	}
	if (IsGeometryNotReady(Run.GetError()) && Retry->Attempts < MaximumGeometryRetries)
	{
		if (SGraphPanel* Panel = Editor->GetGraphPanel()) { Panel->Update(); }
		return;
	}
	StopRetry(*Retry);
	FMessageDialog::Open(
		EAppMsgType::Ok,
		FText::FromString(FString::Printf(TEXT("Graph Formatter comparison could not start.\n\n%s"), *Run.GetError()))
	);
}

void ScheduleOpenRetry(SGraphEditor& SourceEditor, UObject& ContextObject)
{
	const TSharedRef<FOpenRetry> Retry = MakeShared<FOpenRetry>();
	Retry->Editor = StaticCastSharedRef<SGraphEditor>(SourceEditor.AsShared());
	Retry->Context = &ContextObject;
	*Retry->Handle = FSlateApplication::Get().OnPostTick().AddLambda([Retry](float) { RetryOpen(Retry); });
}
} // namespace BenchmarkPrivate

TValueOrError<void, FString> FGraphFormatterBenchmark::Open(SGraphEditor& SourceEditor, UObject& ContextObject)
{
	FBenchmarkRunOrError Run = CreateRun(SourceEditor, ContextObject);
	if (Run.HasValue())
	{
		OpenRunWindow(Run.GetValue());
		return MakeValue();
	}
	SGraphPanel* SourcePanel = SourceEditor.GetGraphPanel();
	if (!IsGeometryNotReady(Run.GetError()) || !FSlateApplication::IsInitialized() || SourcePanel == nullptr)
	{
		return MakeError(Run.StealError());
	}
	SourcePanel->Update();
	ScheduleOpenRetry(SourceEditor, ContextObject);
	return MakeValue();
}
} // namespace GraphFormatter::Benchmark
