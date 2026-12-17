// Copyright Unknown Worlds, Inc. All rights reserved.

#include "Scorecard/GraphFormatterScorecard.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Benchmark/GraphFormatterBenchmarkMetrics.h"
#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptBlueprint.h"
#include "Engine/World.h"
#include "FormatterLog.h"
#include "FormatterSettings.h"
#include "GraphFormattingStyle.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2ExecutionSpine.h"
#include "K2/K2GraphFormatter.h"
#include "K2/K2InputWire.h"
#include "K2/K2RerouteRouter.h"
#include "K2/TransientBlueprintCopy.h"
#include "K2Node.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_Knot.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Containers/Ticker.h"
#include "SNodePanel.h"
#include "Styling/AppStyle.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace GraphFormatter::Scorecard
{
namespace
{
constexpr double FallbackNodeWidth = 160.0;
constexpr double FallbackNodeHeight = 80.0;
constexpr double FallbackPinTop = 32.0;
constexpr double FallbackPinPitch = 24.0;
constexpr int32 SchemaVersion = 1;

const K2::FGraphGeometrySnapshot* GMeasuredGeometry = nullptr;

struct FScopedMeasuredGeometry
{
	explicit FScopedMeasuredGeometry(const K2::FGraphGeometrySnapshot* Geometry)
		: Previous(GMeasuredGeometry)
	{ GMeasuredGeometry = Geometry; }
	~FScopedMeasuredGeometry() { GMeasuredGeometry = Previous; }
	const K2::FGraphGeometrySnapshot* Previous;
};

[[nodiscard]]
bool IsExecutionPin(const UEdGraphPin& Pin)
{ return Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }

[[nodiscard]]
FString NodeIdentity(const UEdGraphNode& Node)
{ return Node.NodeGuid.IsValid() ? Node.NodeGuid.ToString(EGuidFormats::Digits) : Node.GetName(); }

[[nodiscard]]
FVector2D ResolveNodeSize(const UEdGraphNode& Node)
{
	if (Node.IsA<UK2Node_Knot>()) { return FVector2D(K2::RerouteKnotWidth, K2::RerouteKnotHeight); }
	if (const K2::FGraphNodeGeometrySnapshot* Measured = GMeasuredGeometry != nullptr ? GMeasuredGeometry->FindNode(&Node)
																					  : nullptr;
		Measured != nullptr && Measured->Bounds.IsSet())
	{
		const FSlateRect& Bounds = Measured->Bounds.GetValue();
		return FVector2D(Bounds.Right - Bounds.Left, Bounds.Bottom - Bounds.Top);
	}
	return FVector2D(
		Node.NodeWidth >= 1 ? static_cast<double>(Node.NodeWidth) : FallbackNodeWidth,
		Node.NodeHeight >= 1 ? static_cast<double>(Node.NodeHeight) : FallbackNodeHeight
	);
}

[[nodiscard]]
int32 DirectionOrdinal(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	int32 Ordinal = 0;
	if (Node == nullptr) { return Ordinal; }
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate == &Pin) { break; }
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction) { ++Ordinal; }
	}
	return Ordinal;
}

[[nodiscard]]
FVector2D ResolvePinAnchor(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return FVector2D::ZeroVector; }
	const FVector2D Position(Node->NodePosX, Node->NodePosY);
	const FVector2D Size = ResolveNodeSize(*Node);
	if (Node->IsA<UK2Node_Knot>()) { return Position + Size * 0.5; }
	if (const K2::FGraphPinGeometrySnapshot* Measured = GMeasuredGeometry != nullptr ? GMeasuredGeometry->FindPin(&Pin)
																					 : nullptr)
	{
		return Position + Measured->NodeOffset;
	}
	const double MaximumY = FMath::Max(FallbackPinTop, Size.Y - FallbackPinPitch * 0.5);
	const double Y = FMath::Clamp(
		FallbackPinTop + static_cast<double>(DirectionOrdinal(Pin)) * FallbackPinPitch, FallbackPinTop, MaximumY
	);
	return Position + FVector2D(Pin.Direction == EGPD_Input ? 0.0 : Size.X, Y);
}

[[nodiscard]]
bool IsPreferredExecutionPin(const UEdGraphPin& Pin)
{ return K2::IsSpineExecutionPin(Pin); }

[[nodiscard]]
TOptional<FVector2D> AverageLinkedAnchor(const UEdGraphPin& Pin)
{
	FVector2D Sum = FVector2D::ZeroVector;
	int32 Count = 0;
	for (const UEdGraphPin* Linked : Pin.LinkedTo)
	{
		if (Linked == nullptr) { continue; }
		Sum += ResolvePinAnchor(*Linked);
		++Count;
	}
	if (Count == 0) { return {}; }
	return Sum / static_cast<double>(Count);
}

[[nodiscard]]
K2::EKnotTangent KnotTangentOf(const UEdGraphNode* Node)
{
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr || Knot->GetInputPin() == nullptr || Knot->GetOutputPin() == nullptr)
	{
		return K2::EKnotTangent::Forward;
	}
	const TOptional<FVector2D> Left = AverageLinkedAnchor(*Knot->GetInputPin());
	const TOptional<FVector2D> Right = AverageLinkedAnchor(*Knot->GetOutputPin());
	if (Left.IsSet() && Right.IsSet())
	{
		return Right->X < Left->X ? K2::EKnotTangent::Reversed : K2::EKnotTangent::Forward;
	}
	const FVector2D Center = ResolvePinAnchor(*Knot->GetOutputPin());
	if (Left.IsSet()) { return Center.X < Left->X ? K2::EKnotTangent::Reversed : K2::EKnotTangent::Forward; }
	return Right.IsSet() && Right->X < Center.X ? K2::EKnotTangent::Reversed : K2::EKnotTangent::Forward;
}

struct FLogicalPath
{
	const UEdGraphPin* Target = nullptr;
	TArray<FVector2D> Waypoints;
};

void ResolveLogicalPaths(
	const UEdGraphPin& Input, TSet<const UEdGraphPin*>& Traversal, TArray<FVector2D>& Waypoints, TArray<FLogicalPath>& OutPaths
)
{
	if (Traversal.Contains(&Input)) { return; }
	Traversal.Add(&Input);
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Input.GetOwningNodeUnchecked());
	if (Knot == nullptr || !K2::FK2RerouteRouter::IsGeneratedRerouteNode(Knot) || &Input != Knot->GetInputPin())
	{
		OutPaths.Add(FLogicalPath{ &Input, Waypoints });
		Traversal.Remove(&Input);
		return;
	}
	Waypoints.Add(ResolvePinAnchor(Input));
	if (const UEdGraphPin* KnotOutput = Knot->GetOutputPin())
	{
		for (const UEdGraphPin* Linked : KnotOutput->LinkedTo)
		{
			if (Linked != nullptr) { ResolveLogicalPaths(*Linked, Traversal, Waypoints, OutPaths); }
		}
	}
	Waypoints.Pop(EAllowShrinking::No);
	Traversal.Remove(&Input);
}

[[nodiscard]]
TArray<TSharedPtr<FJsonValue>> PointArray(TConstArrayView<FVector2D> Points)
{
	TArray<TSharedPtr<FJsonValue>> Values;
	Values.Reserve(Points.Num());
	for (const FVector2D& Point : Points)
	{
		Values.Add(
			MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>{
				MakeShared<FJsonValueNumber>(FMath::RoundToDouble(Point.X * 10.0) / 10.0),
				MakeShared<FJsonValueNumber>(FMath::RoundToDouble(Point.Y * 10.0) / 10.0),
			})
		);
	}
	return Values;
}

[[nodiscard]]
FString DescribeEntry(const UEdGraphNode& Node, const UEdGraph& Graph)
{
	if (Node.IsA<UK2Node_FunctionEntry>()) { return TEXT("Function:") + Graph.GetName(); }
	if (const UK2Node_CustomEvent* Custom = Cast<UK2Node_CustomEvent>(&Node))
	{
		return TEXT("CustomEvent:") + Custom->GetFunctionName().ToString();
	}
	if (const UK2Node_Event* Event = Cast<UK2Node_Event>(&Node))
	{
		return TEXT("Event:") + Event->GetFunctionName().ToString();
	}
	return TEXT("Other:") + Node.GetNodeTitle(ENodeTitleType::ListView).ToString();
}

[[nodiscard]]
FString ClassifyNode(const UEdGraphNode& Node)
{
	if (Node.IsA<UEdGraphNode_Comment>()) { return TEXT("comment"); }
	if (Node.IsA<UK2Node_Knot>()) { return TEXT("knot"); }
	if (const UK2Node* K2Node = Cast<UK2Node>(&Node); K2Node != nullptr && K2Node->IsNodePure())
	{
		return TEXT("pure");
	}
	bool bExecIn = false;
	bool bExecOut = false;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
		(Pin->Direction == EGPD_Input ? bExecIn : bExecOut) = true;
	}
	return bExecOut && !bExecIn ? TEXT("entry") : TEXT("exec");
}

[[nodiscard]]
FVector2D CapturedNodeSize(const UEdGraphNode& Node, const FString& Kind)
{
	if (Kind == TEXT("comment"))
	{
		return FVector2D(static_cast<double>(Node.NodeWidth), static_cast<double>(Node.NodeHeight));
	}
	return ResolveNodeSize(Node);
}

[[nodiscard]]
TSharedRef<FJsonObject> CaptureNodeRecord(const UEdGraphNode& Node, const UEdGraph& Graph)
{
	const FString Kind = ClassifyNode(Node);
	const FVector2D Size = CapturedNodeSize(Node, Kind);
	TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
	Record->SetStringField(TEXT("id"), NodeIdentity(Node));
	Record->SetStringField(TEXT("name"), Node.GetName());
	Record->SetStringField(TEXT("class"), Node.GetClass()->GetName());
	Record->SetStringField(TEXT("title"), Node.GetNodeTitle(ENodeTitleType::ListView).ToString());
	Record->SetStringField(TEXT("kind"), Kind);
	Record->SetBoolField(TEXT("stacked_input"), K2::IsStackedInputSource(Node));
	Record->SetBoolField(TEXT("generated"), K2::FK2RerouteRouter::IsGeneratedRerouteNode(&Node));
	Record->SetNumberField(TEXT("x"), Node.NodePosX);
	Record->SetNumberField(TEXT("y"), Node.NodePosY);
	Record->SetNumberField(TEXT("w"), Size.X);
	Record->SetNumberField(TEXT("h"), Size.Y);
	if (Kind == TEXT("entry")) { Record->SetStringField(TEXT("entry"), DescribeEntry(Node, Graph)); }
	return Record;
}

[[nodiscard]]
TArray<FLogicalPath> LogicalPathsFrom(const UEdGraphPin& Input)
{
	TSet<const UEdGraphPin*> Traversal;
	TArray<FVector2D> Waypoints;
	TArray<FLogicalPath> Paths;
	ResolveLogicalPaths(Input, Traversal, Waypoints, Paths);
	return Paths;
}

[[nodiscard]]
bool IsCapturableTarget(const FLogicalPath& Path)
{
	return Path.Target != nullptr && Path.Target->GetOwningNodeUnchecked() != nullptr
		&& Path.Target->Direction == EGPD_Input;
}

[[nodiscard]]
TArray<FVector2D> LogicalPolyline(const UEdGraphPin& Output, const FLogicalPath& Path)
{
	TArray<FVector2D> Logical;
	Logical.Add(ResolvePinAnchor(Output));
	Logical.Append(Path.Waypoints);
	Logical.Add(ResolvePinAnchor(*Path.Target));
	return Logical;
}

[[nodiscard]]
TSharedRef<FJsonObject> CaptureWireRecord(const UEdGraphNode& Source, const UEdGraphPin& Output, const FLogicalPath& Path)
{
	const UEdGraphPin& Input = *Path.Target;
	const UEdGraphNode& Target = *Input.GetOwningNode();
	const TArray<FVector2D> Logical = LogicalPolyline(Output, Path);
	const K2::FWireEndTangents Tangents{ KnotTangentOf(&Source), KnotTangentOf(&Target) };
	const bool bExecution = IsExecutionPin(Output) && IsExecutionPin(Input);
	const bool bPrimary = bExecution && IsPreferredExecutionPin(Output) && IsPreferredExecutionPin(Input);
	TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
	Record->SetStringField(TEXT("from"), NodeIdentity(Source));
	Record->SetStringField(TEXT("to"), NodeIdentity(Target));
	Record->SetStringField(TEXT("from_pin"), Output.PinName.ToString());
	Record->SetStringField(TEXT("to_pin"), Input.PinName.ToString());
	Record->SetBoolField(TEXT("exec"), bExecution);
	Record->SetBoolField(TEXT("input"), K2::IsInputWire(Output, Input));
	Record->SetBoolField(TEXT("primary"), bPrimary);
	Record->SetNumberField(TEXT("knots"), Path.Waypoints.Num());
	Record->SetArrayField(TEXT("logical"), PointArray(Logical));
	Record->SetArrayField(TEXT("points"), PointArray(K2::FK2RerouteRouter::BuildRenderedPolyline(Logical, Tangents)));
	return Record;
}

void AppendNodeWires(const UEdGraphNode& Node, TArray<TSharedPtr<FJsonValue>>& Wires)
{
	for (const UEdGraphPin* Output : Node.Pins)
	{
		if (Output == nullptr || Output->Direction != EGPD_Output) { continue; }
		for (const UEdGraphPin* Linked : Output->LinkedTo)
		{
			if (Linked == nullptr) { continue; }
			for (const FLogicalPath& Path : LogicalPathsFrom(*Linked))
			{
				if (!IsCapturableTarget(Path)) { continue; }
				Wires.Add(MakeShared<FJsonValueObject>(CaptureWireRecord(Node, *Output, Path)));
			}
		}
	}
}

[[nodiscard]]
TSharedRef<FJsonObject> CaptureState(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot* Geometry)
{
	const FScopedMeasuredGeometry Scoped(Geometry);
	TArray<TSharedPtr<FJsonValue>> Nodes;
	TArray<TSharedPtr<FJsonValue>> Wires;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = Pointer.Get();
		if (Node == nullptr) { continue; }
		Nodes.Add(MakeShared<FJsonValueObject>(CaptureNodeRecord(*Node, Graph)));
		if (!K2::FK2RerouteRouter::IsGeneratedRerouteNode(Node)) { AppendNodeWires(*Node, Wires); }
	}
	TSharedRef<FJsonObject> State = MakeShared<FJsonObject>();
	State->SetArrayField(TEXT("nodes"), Nodes);
	State->SetArrayField(TEXT("wires"), Wires);
	return State;
}

[[nodiscard]]
TSharedRef<FJsonObject> MetricsToJson(const Benchmark::FGraphQualityMetrics& Metrics)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetNumberField(TEXT("node_overlaps"), Metrics.NodeOverlapCount);
	Json->SetNumberField(TEXT("backward_exec"), Metrics.BackwardExecutionEdgeCount);
	Json->SetNumberField(TEXT("backward_data"), Metrics.BackwardDataEdgeCount);
	Json->SetNumberField(TEXT("non_straight_primary_exec"), Metrics.NonStraightPrimaryExecutionEdgeCount);
	Json->SetNumberField(TEXT("exec_crossings"), Metrics.ExecutionCrossingCount);
	Json->SetNumberField(TEXT("data_crossings"), Metrics.DataCrossingCount);
	Json->SetNumberField(TEXT("wire_through_node"), Metrics.WireThroughNodeCount);
	Json->SetNumberField(TEXT("insufficient_exec_gaps"), Metrics.InsufficientExecutionGapCount);
	Json->SetNumberField(TEXT("off_grid_x"), Metrics.OffGridXCount);
	Json->SetNumberField(TEXT("off_grid_y"), Metrics.OffGridYCount);
	Json->SetNumberField(TEXT("bends"), Metrics.BendCount);
	Json->SetNumberField(TEXT("backward_data_distance"), Metrics.BackwardDataDistance);
	Json->SetNumberField(TEXT("wire_length"), Metrics.TotalRenderedWireLength);
	Json->SetNumberField(TEXT("drawing_area"), Metrics.DrawingArea);
	Json->SetNumberField(TEXT("composite_penalty"), Metrics.CompositePenalty);
	return Json;
}

[[nodiscard]]
const TCHAR* DescribeStatus(const K2::EK2FormatStatus Status)
{
	switch (Status)
	{
		case K2::EK2FormatStatus::Formatted:
			return TEXT("Formatted");
		case K2::EK2FormatStatus::NoChanges:
			return TEXT("NoChanges");
		case K2::EK2FormatStatus::UnsupportedGraph:
			return TEXT("UnsupportedGraph");
		case K2::EK2FormatStatus::InvalidGeometry:
			return TEXT("InvalidGeometry");
		case K2::EK2FormatStatus::LayoutFailed:
			return TEXT("LayoutFailed");
	}
	return TEXT("Unknown");
}

[[nodiscard]]
TSharedRef<FJsonObject> ResultToJson(const K2::FK2FormatResult& Result)
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	Json->SetStringField(TEXT("status"), DescribeStatus(Result.Status));
	Json->SetBoolField(TEXT("safety_rejected"), Result.bSafetyRejected);
	Json->SetNumberField(TEXT("moved"), Result.MovedNodeCount);
	Json->SetNumberField(TEXT("knots"), Result.CreatedKnotCount);
	Json->SetNumberField(TEXT("removed_knots"), Result.RemovedKnotCount);
	Json->SetNumberField(TEXT("routed"), Result.RoutedWireCount);
	Json->SetNumberField(TEXT("skipped_routes"), Result.SkippedRerouteWireCount);
	Json->SetStringField(TEXT("message"), Result.Message);
	TArray<TSharedPtr<FJsonValue>> Diagnostics;
	for (const FString& Diagnostic : Result.Diagnostics)
	{
		Diagnostics.Add(MakeShared<FJsonValueString>(Diagnostic));
	}
	Json->SetArrayField(TEXT("diagnostics"), Diagnostics);
	return Json;
}

[[nodiscard]]
TOptional<TSet<UEdGraphNode*>> FormatScopeOf(UEdGraph& Graph)
{
	if (Cast<UEdGraphSchema_K2>(Graph.GetSchema()) == nullptr) { return {}; }
	TSet<UEdGraphNode*> Scope;
	int32 RealNodes = 0;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		if (Node == nullptr) { continue; }
		if (!Node->IsA<UEdGraphNode_Comment>() && !Node->IsA<UK2Node>()) { return {}; }
		Scope.Add(Node);
		RealNodes += Node->IsA<UK2Node>() ? 1 : 0;
	}
	if (RealNodes < 2) { return {}; }
	return Scope;
}

TAutoConsoleVariable<int32> CVarScorecardRemoveUserReroutes(
	TEXT("GraphFormatter.Scorecard.RemoveUserReroutes"),
	0,
	TEXT("Scorecard only: before formatting the transient copy, replace user reroute nets by direct links ")
		TEXT("from their source pins to their reader pins. 0: off; 1: every net; 2: nets with one source and one ")
			TEXT("reader; 3: nets with one reader.")
);

enum class EUserRerouteRemoval : uint8
{
	Off = 0,
	EveryNet = 1,
	OneSourceAndOneReader = 2,
	OneReader = 3,
};

[[nodiscard]]
EUserRerouteRemoval ReadUserRerouteRemoval()
{
	const int32 Value = CVarScorecardRemoveUserReroutes.GetValueOnAnyThread();
	const bool bIsKnownValue = Value >= static_cast<int32>(EUserRerouteRemoval::Off)
							&& Value <= static_cast<int32>(EUserRerouteRemoval::OneReader);
	if (bIsKnownValue) { return static_cast<EUserRerouteRemoval>(Value); }
	UE_LOG(LogGraphFormatter, Warning, TEXT("GraphFormatter.Scorecard.RemoveUserReroutes=%d is not 0-3; treated as 0."), Value);
	return EUserRerouteRemoval::Off;
}

struct FUserRerouteNet
{
	TArray<UK2Node_Knot*> Knots;
	TArray<UEdGraphPin*> Sources;
	TArray<UEdGraphPin*> Readers;
	bool bHasProtectedKnot = false;
};

[[nodiscard]]
TArray<UK2Node_Knot*> CollectUserKnots(UEdGraph& Graph)
{
	TArray<UK2Node_Knot*> Knots;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Pointer.Get());
		if (Knot != nullptr && !K2::FK2RerouteRouter::IsGeneratedRerouteNode(Knot) && Knot->GetInputPin() != nullptr
			&& Knot->GetOutputPin() != nullptr)
		{
			Knots.Add(Knot);
		}
	}
	return Knots;
}

[[nodiscard]]
bool IsProtectedKnot(const UK2Node_Knot& Knot)
{ return !Knot.NodeComment.IsEmpty() || K2::FK2RerouteRouter::IsGeneratedRerouteNode(&Knot); }

class FUserRerouteNetWalk
{
public:
	explicit FUserRerouteNetWalk(TSet<UK2Node_Knot*>& InVisited)
		: Visited(InVisited)
	{
	}

	[[nodiscard]]
	FUserRerouteNet Walk(UK2Node_Knot& Start)
	{
		Enqueue(Start);
		while (!Pending.IsEmpty())
		{
			VisitKnot(*Pending.Pop(EAllowShrinking::No));
		}
		return MoveTemp(Net);
	}

private:
	void Enqueue(UK2Node_Knot& Knot)
	{
		if (Visited.Contains(&Knot)) { return; }
		Visited.Add(&Knot);
		Pending.Add(&Knot);
	}

	void FollowPin(const UEdGraphPin& Pin, TArray<UEdGraphPin*>& OutsidePins)
	{
		for (UEdGraphPin* Linked : Pin.LinkedTo)
		{
			if (Linked == nullptr) { continue; }
			if (UK2Node_Knot* Other = Cast<UK2Node_Knot>(Linked->GetOwningNode())) { Enqueue(*Other); }
			else
			{
				OutsidePins.AddUnique(Linked);
			}
		}
	}

	void VisitKnot(UK2Node_Knot& Knot)
	{
		Net.Knots.Add(&Knot);
		Net.bHasProtectedKnot |= IsProtectedKnot(Knot);
		if (const UEdGraphPin* Input = Knot.GetInputPin()) { FollowPin(*Input, Net.Sources); }
		if (const UEdGraphPin* Output = Knot.GetOutputPin()) { FollowPin(*Output, Net.Readers); }
	}

	TSet<UK2Node_Knot*>& Visited;
	TArray<UK2Node_Knot*> Pending;
	FUserRerouteNet Net;
};

[[nodiscard]]
bool IsRemovableNet(const FUserRerouteNet& Net, const EUserRerouteRemoval Removal)
{
	const int32 SourceCount = Net.Sources.Num();
	const int32 ReaderCount = Net.Readers.Num();
	const bool bHasBothEnds = SourceCount > 0 && ReaderCount > 0;
	const bool bIsManyToMany = SourceCount > 1 && ReaderCount > 1;
	if (Net.bHasProtectedKnot || !bHasBothEnds || bIsManyToMany) { return false; }
	switch (Removal)
	{
		case EUserRerouteRemoval::EveryNet:
			return true;
		case EUserRerouteRemoval::OneSourceAndOneReader:
			return SourceCount == 1 && ReaderCount == 1;
		case EUserRerouteRemoval::OneReader:
			return ReaderCount == 1;
		case EUserRerouteRemoval::Off:
			return false;
	}
	return false;
}

int32 ReplaceNetByDirectLinks(UEdGraph& Graph, const FUserRerouteNet& Net)
{
	for (UK2Node_Knot* Knot : Net.Knots)
	{
		Knot->BreakAllNodeLinks();
		Graph.RemoveNode(Knot);
	}
	for (UEdGraphPin* Source : Net.Sources)
	{
		for (UEdGraphPin* Reader : Net.Readers)
		{
			if (!Source->LinkedTo.Contains(Reader)) { Source->MakeLinkTo(Reader, false); }
		}
	}
	return Net.Knots.Num();
}

int32 RemoveUserReroutes(UEdGraph& Graph, const EUserRerouteRemoval Removal)
{
	TSet<UK2Node_Knot*> Visited;
	int32 Removed = 0;
	for (UK2Node_Knot* Start : CollectUserKnots(Graph))
	{
		if (Visited.Contains(Start)) { continue; }
		const FUserRerouteNet Net = FUserRerouteNetWalk(Visited).Walk(*Start);
		if (IsRemovableNet(Net, Removal)) { Removed += ReplaceNetByDirectLinks(Graph, Net); }
	}
	return Removed;
}

[[nodiscard]]
FString SanitizeFileName(FString Name)
{
	for (TCHAR& Character : Name)
	{
		if (!FChar::IsAlnum(Character) && Character != TEXT('_') && Character != TEXT('-')) { Character = TEXT('_'); }
	}
	return Name;
}

[[nodiscard]]
EFileWrite WriteJson(const TSharedRef<FJsonObject>& Json, const FString& Path)
{
	FString Text;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
	const bool bWritten = FJsonSerializer::Serialize(Json, Writer)
					   && FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	return bWritten ? EFileWrite::Written : EFileWrite::Failed;
}

[[nodiscard]]
TArray<FString> SplitList(const FString& Value)
{
	TArray<FString> Items;
	Value.ParseIntoArray(Items, TEXT("+"), true);
	for (FString& Item : Items)
	{
		Item.TrimStartAndEndInline();
	}
	return Items;
}

constexpr int32 AssetsPerGarbageCollection = 25;
constexpr double BenchmarkGridSize = 16.0;

enum class EQuitWhenDone : uint8
{
	Stay,
	Quit,
};

enum class EScorecardMode : uint8
{
	Canonical,
	Preserve,
};

enum class EScorecardGeometry : uint8
{
	Detached,
	Persisted,
};

enum class EScorecardEdit : uint8
{
	None,
	RemoveStackedInput,
	BypassExecStep,
};

enum class EAssetOutcome : uint8
{
	Skipped,
	Scored,
};

struct FScorecardOptions
{
	FString OutDirectory;
	FString Paths;
	FString Assets;
	FString AssetsFile;
	FString Rules;
	EScorecardGeometry Geometry{ EScorecardGeometry::Detached };
	EScorecardMode Mode{ EScorecardMode::Canonical };
	EScorecardEdit Edit{ EScorecardEdit::None };
	int32 Limit{ 0 };
	int32 RouteOverride{ -1 };
	int32 RoutingBudget{ 1000000 };
};

struct FScorecardAssets
{
	TArray<FString> Listed;
	TArray<FString> ObjectPaths;
	TArray<FString> SkippedMissing;
	int32 SkippedNotGraph{ 0 };
};

struct FScorecardTally
{
	TArray<TSharedPtr<FJsonValue>> Written;
	TArray<TSharedPtr<FJsonValue>> WriteFailed;
	TArray<TSharedPtr<FJsonValue>> Renamed;
	TSet<FString> UsedFileNames;
	int32 GraphCount{ 0 };
	int32 LoadFailed{ 0 };
	int32 GraphsUnmatched{ 0 };
};

struct FScorecardAsset
{
	const FString& ObjectPath;
	UBlueprint& Source;
	UBlueprint& Working;
};

struct FScorecardGraph
{
	const FScorecardOptions& Options;
	const FScorecardAsset& Asset;
	UEdGraph& SourceGraph;
	UEdGraph& Graph;
	K2::EK2WireRouting WireRouting{ K2::EK2WireRouting::Keep };
};

struct FPreparedFormat
{
	TSet<UEdGraphNode*> Scope;
	K2::FGraphGeometrySnapshot Geometry;
};

struct FEditRemoval
{
	UEdGraphNode* Removed{ nullptr };
	UEdGraphPin* BypassFrom{ nullptr };
	UEdGraphPin* BypassTo{ nullptr };
};

[[nodiscard]]
EQuitWhenDone SplitQuitSuffix(FString& Line)
{
	int32 Separator = INDEX_NONE;
	if (!Line.FindChar(TEXT(';'), Separator)) { return EQuitWhenDone::Stay; }
	const bool bQuit = Line.Mid(Separator + 1).TrimStartAndEnd().Equals(TEXT("Quit"), ESearchCase::IgnoreCase);
	Line.LeftInline(Separator);
	return bQuit ? EQuitWhenDone::Quit : EQuitWhenDone::Stay;
}

[[nodiscard]]
EScorecardEdit ParseEditMode(const int32 EditMode)
{
	if (EditMode == 0) { return EScorecardEdit::None; }
	return EditMode == 2 ? EScorecardEdit::BypassExecStep : EScorecardEdit::RemoveStackedInput;
}

[[nodiscard]]
FScorecardOptions ParseScorecardOptions(const FString& Line)
{
	FScorecardOptions Options;
	FString RulesValue;
	FString GeometryValue = TEXT("detached");
	FString ModeValue = TEXT("canonical");
	int32 EditMode = 0;
	FParse::Value(*Line, TEXT("Out="), Options.OutDirectory, false);
	FParse::Value(*Line, TEXT("Paths="), Options.Paths, false);
	FParse::Value(*Line, TEXT("Assets="), Options.Assets, false);
	FParse::Value(*Line, TEXT("AssetsFile="), Options.AssetsFile, false);
	FParse::Value(*Line, TEXT("Rules="), RulesValue, false);
	FParse::Value(*Line, TEXT("Limit="), Options.Limit);
	FParse::Value(*Line, TEXT("Route="), Options.RouteOverride);
	FParse::Value(*Line, TEXT("RoutingBudget="), Options.RoutingBudget);
	FParse::Value(*Line, TEXT("Geometry="), GeometryValue);
	FParse::Value(*Line, TEXT("Mode="), ModeValue);
	FParse::Value(*Line, TEXT("Edit="), EditMode);
	Options.Rules = RulesValue.Replace(TEXT("+"), TEXT("\n"));
	Options.Geometry = GeometryValue != TEXT("persisted") ? EScorecardGeometry::Detached : EScorecardGeometry::Persisted;
	Options.Mode = ModeValue == TEXT("preserve") ? EScorecardMode::Preserve : EScorecardMode::Canonical;
	Options.Edit = ParseEditMode(EditMode);
	return Options;
}

[[nodiscard]]
TOptional<TArray<FString>> ReadListedAssets(const FScorecardOptions& Options)
{
	TArray<FString> Listed = SplitList(Options.Assets);
	if (Options.AssetsFile.IsEmpty()) { return Listed; }
	TArray<FString> FileLines;
	if (!FFileHelper::LoadFileToStringArray(FileLines, *Options.AssetsFile))
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("GraphFormatter.Scorecard: could not read AssetsFile=%s"), *Options.AssetsFile);
		return {};
	}
	for (FString& FileLine : FileLines)
	{
		FileLine.TrimStartAndEndInline();
		if (!FileLine.IsEmpty()) { Listed.AddUnique(FileLine); }
	}
	return Listed;
}

void ScanListedFiles(IAssetRegistry& Registry, const TArray<FString>& Listed)
{
	TArray<FString> Files;
	for (const FString& Path : Listed)
	{
		FString File;
		const FString Package = FPackageName::ObjectPathToPackageName(Path);
		if (FPackageName::DoesPackageExist(Package, &File)) { Files.Add(File); }
	}
	Registry.ScanFilesSynchronous(Files);
}

[[nodiscard]]
bool IsGraphAsset(const FAssetData& Data)
{ return Data.IsInstanceOf(UBlueprint::StaticClass()) || Data.IsInstanceOf(UWorld::StaticClass()); }

void ClassifyListedAssets(const IAssetRegistry& Registry, FScorecardAssets& Assets)
{
	for (const FString& Path : Assets.Listed)
	{
		const FAssetData Data = Registry.GetAssetByObjectPath(FSoftObjectPath(Path));
		if (!Data.IsValid()) { Assets.SkippedMissing.Add(Path); }
		else if (IsGraphAsset(Data)) { Assets.ObjectPaths.AddUnique(Path); }
		else
		{
			++Assets.SkippedNotGraph;
		}
	}
}

void AddAssetsUnderPaths(IAssetRegistry& Registry, const FString& PathsValue, TArray<FString>& ObjectPaths)
{
	TArray<FString> Paths = SplitList(PathsValue);
	Registry.ScanPathsSynchronous(Paths, true);
	FARFilter Filter;
	Filter.ClassPaths.Add(UBlueprint::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	Filter.bRecursivePaths = true;
	for (const FString& Path : Paths)
	{
		Filter.PackagePaths.Add(FName(*Path));
	}
	TArray<FAssetData> Assets;
	Registry.GetAssets(Filter, Assets);
	for (const FAssetData& Asset : Assets)
	{
		ObjectPaths.AddUnique(Asset.GetObjectPathString());
	}
}

[[nodiscard]]
TOptional<FScorecardAssets> CollectScorecardAssets(const FScorecardOptions& Options)
{
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TOptional<TArray<FString>> Listed = ReadListedAssets(Options);
	if (!Listed.IsSet()) { return {}; }
	FScorecardAssets Assets;
	Assets.Listed = MoveTemp(Listed.GetValue());
	if (!Assets.Listed.IsEmpty())
	{
		ScanListedFiles(Registry, Assets.Listed);
		ClassifyListedAssets(Registry, Assets);
	}
	if (!Options.Paths.IsEmpty()) { AddAssetsUnderPaths(Registry, Options.Paths, Assets.ObjectPaths); }
	Assets.ObjectPaths.Sort();
	if (Options.Limit > 0 && Assets.ObjectPaths.Num() > Options.Limit) { Assets.ObjectPaths.SetNum(Options.Limit); }
	return Assets;
}

[[nodiscard]]
FString ModeRulesFor(const FScorecardOptions& Options)
{
	FString ModeRules =
		FString::Printf(TEXT("WorkBudgetPerPass = %d"), FMath::Clamp(Options.RoutingBudget, 1000, 100000000));
	if (Options.Mode == EScorecardMode::Preserve) { ModeRules += TEXT("\nLayoutMode = PreserveHumanLayout"); }
	return ModeRules;
}

[[nodiscard]]
bool IsRoutingWires(const FScorecardOptions& Options, const FGraphFormattingStyle& Style)
{ return Options.RouteOverride >= 0 ? Options.RouteOverride != 0 : Style.bRouteWiresOnFormat; }

[[nodiscard]]
K2::EK2WireRouting WireRoutingFor(const FScorecardOptions& Options, const FGraphFormattingStyle& Style)
{ return IsRoutingWires(Options, Style) ? K2::EK2WireRouting::Route : K2::EK2WireRouting::Keep; }

[[nodiscard]]
K2::FGraphGeometrySnapshot MeasureGraph(const UEdGraph& Target, const EScorecardGeometry Geometry)
{
	K2::FGraphGeometrySnapshot Snapshot = Geometry == EScorecardGeometry::Detached
											? K2::FGraphGeometrySnapshot::CaptureDetached(Target)
											: K2::FGraphGeometrySnapshot();
	Snapshot.Status = K2::EGraphGeometrySnapshotStatus::Ready;
	return Snapshot;
}

[[nodiscard]]
TSharedRef<FJsonObject> MeasureBenchmark(
	const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry, const Benchmark::FGraphBenchmarkBaseline& Baseline
)
{ return MetricsToJson(Benchmark::MeasureGraphQuality(Graph, Geometry, Baseline, BenchmarkGridSize)); }

[[nodiscard]]
TSharedRef<FJsonObject> StartRecord(const FScorecardGraph& Context, const double CellSize)
{
	TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
	Record->SetNumberField(TEXT("schema"), SchemaVersion);
	Record->SetStringField(TEXT("asset"), Context.Asset.ObjectPath);
	Record->SetStringField(TEXT("graph"), Context.SourceGraph.GetName());
	Record->SetStringField(TEXT("graph_path"), Context.SourceGraph.GetPathName());
	Record->SetStringField(TEXT("rules"), Context.Options.Rules);
	Record->SetBoolField(TEXT("route_wires"), Context.WireRouting == K2::EK2WireRouting::Route);
	Record->SetNumberField(TEXT("cell"), CellSize);
	return Record;
}

[[nodiscard]]
TOptional<FPreparedFormat> PrepareFormat(
	const FScorecardGraph& Context, const TSet<UEdGraphNode*>& Scope, const K2::FGraphGeometrySnapshot& Geometry
)
{
	const EUserRerouteRemoval Removal = ReadUserRerouteRemoval();
	const bool bCollapsed = Removal != EUserRerouteRemoval::Off && RemoveUserReroutes(Context.Graph, Removal) > 0;
	if (!bCollapsed) { return FPreparedFormat{ Scope, Geometry }; }
	TOptional<TSet<UEdGraphNode*>> Rebuilt = FormatScopeOf(Context.Graph);
	if (!Rebuilt.IsSet()) { return {}; }
	return FPreparedFormat{ MoveTemp(Rebuilt.GetValue()), MeasureGraph(Context.Graph, Context.Options.Geometry) };
}

[[nodiscard]]
K2::FK2FormatResult RecordFirstPass(const FScorecardGraph& Context, FJsonObject& Record, const FPreparedFormat& Prepared)
{
	const double FormatStart = FPlatformTime::Seconds();
	K2::FK2FormatResult First =
		K2::FK2GraphFormatter::Format(Context.Graph, Prepared.Geometry, Prepared.Scope, Context.WireRouting);
	Record.SetNumberField(TEXT("format_seconds"), FPlatformTime::Seconds() - FormatStart);
	Record.SetObjectField(TEXT("result"), ResultToJson(First));
	Record.SetObjectField(TEXT("after"), CaptureState(Context.Graph, &Prepared.Geometry));
	return First;
}

[[nodiscard]]
bool IsCandidateElsewhere(const FVector2D& Candidate, const UEdGraphNode& Node)
{ return FMath::RoundToInt(Candidate.X) != Node.NodePosX || FMath::RoundToInt(Candidate.Y) != Node.NodePosY; }

[[nodiscard]]
bool DoesCandidateDiffer(const UEdGraph& Graph, const K2::FK2FormatResult& First)
{
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = Pointer.Get();
		const FVector2D* Candidate = Node != nullptr ? First.PrimaryCandidatePositions.Find(Node->GetFName()) : nullptr;
		if (Candidate != nullptr && IsCandidateElsewhere(*Candidate, *Node)) { return true; }
	}
	return false;
}

void MoveToCandidatePositions(UEdGraph& Graph, const K2::FK2FormatResult& First)
{
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		const FVector2D* Candidate = Node != nullptr ? First.PrimaryCandidatePositions.Find(Node->GetFName()) : nullptr;
		if (Candidate == nullptr) { continue; }
		Node->NodePosX = FMath::RoundToInt(Candidate->X);
		Node->NodePosY = FMath::RoundToInt(Candidate->Y);
	}
}

void RecordCandidate(const FScorecardGraph& Context, FJsonObject& Record, const K2::FK2FormatResult& First)
{
	if (!DoesCandidateDiffer(Context.Graph, First)) { return; }
	const TStrongObjectPtr<UBlueprint> CandidateCopy(
		K2::DuplicateBlueprintKeepingName(Context.Asset.Source, TEXT("ScorecardCandidate"))
	);
	if (!CandidateCopy.IsValid()) { return; }
	const TValueOrError<UEdGraph*, FString> Found =
		K2::FindCopiedGraph(*CandidateCopy, Context.Asset.Source, Context.SourceGraph);
	if (Found.HasError()) { return; }
	UEdGraph* CandidateGraph = Found.GetValue();
	MoveToCandidatePositions(*CandidateGraph, First);
	const K2::FGraphGeometrySnapshot CandidateGeometry = MeasureGraph(*CandidateGraph, Context.Options.Geometry);
	Record.SetObjectField(TEXT("candidate"), CaptureState(*CandidateGraph, &CandidateGeometry));
}

void RecordFormatPass(
	const FScorecardGraph& Context,
	FJsonObject& Record,
	const TSet<UEdGraphNode*>& Scope,
	const TCHAR* ResultField,
	const TCHAR* StateField
)
{
	const K2::FGraphGeometrySnapshot Geometry = MeasureGraph(Context.Graph, Context.Options.Geometry);
	const K2::FK2FormatResult Result = K2::FK2GraphFormatter::Format(Context.Graph, Geometry, Scope, Context.WireRouting);
	Record.SetObjectField(ResultField, ResultToJson(Result));
	const K2::FGraphGeometrySnapshot StateGeometry = MeasureGraph(Context.Graph, Context.Options.Geometry);
	Record.SetObjectField(StateField, CaptureState(Context.Graph, &StateGeometry));
}

void RecordSecondPass(const FScorecardGraph& Context, FJsonObject& Record)
{
	const TOptional<TSet<UEdGraphNode*>> Scope = FormatScopeOf(Context.Graph);
	if (Scope.IsSet()) { RecordFormatPass(Context, Record, Scope.GetValue(), TEXT("second_pass"), TEXT("second")); }
}

[[nodiscard]]
TArray<UEdGraphPin*> WiredExecPins(const UEdGraphNode& Node, const EEdGraphPinDirection Direction)
{
	TArray<UEdGraphPin*> Pins;
	for (UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin != nullptr && Pin->Direction == Direction && !Pin->LinkedTo.IsEmpty() && IsExecutionPin(*Pin))
		{
			Pins.Add(Pin);
		}
	}
	return Pins;
}

[[nodiscard]]
bool HasWiredDataOutput(const UEdGraphNode& Node)
{
	return Node.Pins.ContainsByPredicate(
		[](const UEdGraphPin* Pin)
		{ return Pin != nullptr && Pin->Direction == EGPD_Output && !Pin->LinkedTo.IsEmpty() && !IsExecutionPin(*Pin); }
	);
}

[[nodiscard]]
bool HasLinkedPin(const UEdGraphNode& Node)
{
	return Node.Pins.ContainsByPredicate([](const UEdGraphPin* Pin)
										 { return Pin != nullptr && !Pin->LinkedTo.IsEmpty(); });
}

[[nodiscard]]
TArray<UEdGraphNode*> BranchingNodes(const UEdGraph& Graph)
{
	TArray<UEdGraphNode*> Branching;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		if (Node != nullptr && !Node->IsA<UK2Node_Knot>() && WiredExecPins(*Node, EGPD_Output).Num() >= 2)
		{
			Branching.Add(Node);
		}
	}
	Branching.Sort([](const UEdGraphNode& A, const UEdGraphNode& B) { return A.GetName() < B.GetName(); });
	return Branching;
}

[[nodiscard]]
bool IsSimpleExecStep(const UEdGraphNode& Step)
{
	const TArray<UEdGraphPin*> Inputs = WiredExecPins(Step, EGPD_Input);
	const TArray<UEdGraphPin*> Outputs = WiredExecPins(Step, EGPD_Output);
	const bool bOneWireIn = Inputs.Num() == 1 && Inputs[0]->LinkedTo.Num() == 1;
	const bool bOneWireOut = Outputs.Num() == 1 && Outputs[0]->LinkedTo.Num() == 1;
	return bOneWireIn && bOneWireOut && !HasWiredDataOutput(Step);
}

[[nodiscard]]
TOptional<FEditRemoval> BypassThrough(const UEdGraphNode& Node, UEdGraphPin& Output)
{
	UEdGraphNode* Step = Output.LinkedTo[0] != nullptr ? Output.LinkedTo[0]->GetOwningNodeUnchecked() : nullptr;
	if (Step == nullptr || Step == &Node || Step->IsA<UK2Node_Knot>() || !IsSimpleExecStep(*Step)) { return {}; }
	UEdGraphPin* Next = WiredExecPins(*Step, EGPD_Output)[0]->LinkedTo[0];
	if (Next == nullptr || Next->GetOwningNodeUnchecked() == Step) { return {}; }
	return FEditRemoval{ Step, &Output, Next };
}

[[nodiscard]]
FEditRemoval ChooseExecBypass(const UEdGraph& Graph)
{
	TArray<FEditRemoval> Candidates;
	for (const UEdGraphNode* Node : BranchingNodes(Graph))
	{
		for (UEdGraphPin* Output : WiredExecPins(*Node, EGPD_Output))
		{
			const TOptional<FEditRemoval> Bypass = BypassThrough(*Node, *Output);
			if (Bypass.IsSet()) { Candidates.Add(Bypass.GetValue()); }
		}
	}
	return Candidates.IsEmpty() ? FEditRemoval{} : Candidates[Candidates.Num() / 2];
}

[[nodiscard]]
FEditRemoval ChooseStackedInput(const UEdGraph& Graph)
{
	FEditRemoval Removal;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		if (Node == nullptr || !HasLinkedPin(*Node) || !K2::IsStackedInputSource(*Node)) { continue; }
		if (Removal.Removed == nullptr || Node->GetName() < Removal.Removed->GetName()) { Removal.Removed = Node; }
	}
	return Removal;
}

[[nodiscard]]
FEditRemoval ChooseEditRemoval(const UEdGraph& Graph, const EScorecardEdit Edit)
{
	switch (Edit)
	{
		case EScorecardEdit::None:
			return FEditRemoval{};
		case EScorecardEdit::RemoveStackedInput:
			return ChooseStackedInput(Graph);
		case EScorecardEdit::BypassExecStep:
			return ChooseExecBypass(Graph);
	}
	return FEditRemoval{};
}

void ApplyEditRemoval(UEdGraph& Graph, const FEditRemoval& Removal)
{
	Removal.Removed->BreakAllNodeLinks();
	Graph.RemoveNode(Removal.Removed);
	if (Removal.BypassFrom != nullptr && Removal.BypassTo != nullptr)
	{
		Removal.BypassFrom->MakeLinkTo(Removal.BypassTo);
	}
}

void RecordEditPass(const FScorecardGraph& Context, FJsonObject& Record)
{
	const FEditRemoval Removal = ChooseEditRemoval(Context.Graph, Context.Options.Edit);
	if (Removal.Removed == nullptr) { return; }
	Record.SetStringField(TEXT("edit_removed"), Removal.Removed->NodeGuid.ToString(EGuidFormats::Digits));
	Record.SetStringField(TEXT("edit_kind"), Removal.BypassFrom != nullptr ? TEXT("exec-bypass") : TEXT("stacked-input"));
	ApplyEditRemoval(Context.Graph, Removal);
	const TOptional<TSet<UEdGraphNode*>> Scope = FormatScopeOf(Context.Graph);
	if (Scope.IsSet()) { RecordFormatPass(Context, Record, Scope.GetValue(), TEXT("edit_pass"), TEXT("edited")); }
}

[[nodiscard]]
TSharedPtr<FJsonObject> RecordGraph(const FScorecardGraph& Context, const double CellSize)
{
	const TOptional<TSet<UEdGraphNode*>> Scope = FormatScopeOf(Context.Graph);
	if (!Scope.IsSet()) { return nullptr; }
	const TSharedRef<FJsonObject> Record = StartRecord(Context, CellSize);
	const K2::FGraphGeometrySnapshot Geometry = MeasureGraph(Context.Graph, Context.Options.Geometry);
	// WHY: MeasureGraph forces Ready so the run continues; coverage keeps a node without bounds visible.
	// Only a detached capture counts nodes, so the field is absent for other geometry modes.
	if (Context.Options.Geometry == EScorecardGeometry::Detached)
	{
		Record->SetBoolField(TEXT("geometry_complete"), Geometry.GetCoverage() == K2::EGraphGeometryCoverage::Complete);
	}
	Record->SetObjectField(TEXT("before"), CaptureState(Context.Graph, &Geometry));
	const Benchmark::FGraphBenchmarkBaseline Baseline = Benchmark::CaptureBaseline(Context.Graph);
	Record->SetObjectField(TEXT("benchmark_before"), MeasureBenchmark(Context.Graph, Geometry, Baseline));
	const TOptional<FPreparedFormat> Prepared = PrepareFormat(Context, Scope.GetValue(), Geometry);
	if (!Prepared.IsSet()) { return nullptr; }
	const K2::FK2FormatResult First = RecordFirstPass(Context, *Record, Prepared.GetValue());
	RecordCandidate(Context, *Record, First);
	Record->SetObjectField(TEXT("benchmark_after"), MeasureBenchmark(Context.Graph, Geometry, Baseline));
	RecordSecondPass(Context, *Record);
	RecordEditPass(Context, *Record);
	return Record;
}

void NoteRenamedFile(FScorecardTally& Tally, const FString& FileName, const FString& PreferredFileName, const UEdGraph& SourceGraph)
{
	UE_LOG(
		LogGraphFormatter,
		Display,
		TEXT("Scorecard: %s is taken; %s goes to %s"),
		*PreferredFileName,
		*SourceGraph.GetPathName(),
		*FileName
	);
	const TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
	Entry->SetStringField(TEXT("file"), FileName);
	Entry->SetStringField(TEXT("preferred"), PreferredFileName);
	Entry->SetStringField(TEXT("graph_path"), SourceGraph.GetPathName());
	Tally.Renamed.Add(MakeShared<FJsonValueObject>(Entry));
}

[[nodiscard]]
FString ClaimFileName(FScorecardTally& Tally, const FString& Stem, const UEdGraph& SourceGraph)
{
	const FString PreferredFileName = Stem + TEXT(".json");
	FString FileName = PreferredFileName;
	for (int32 Suffix = 2; Tally.UsedFileNames.Contains(FileName); ++Suffix)
	{
		FileName = FString::Printf(TEXT("%s__%d.json"), *Stem, Suffix);
	}
	Tally.UsedFileNames.Add(FileName);
	if (FileName != PreferredFileName) { NoteRenamedFile(Tally, FileName, PreferredFileName, SourceGraph); }
	return FileName;
}

void WriteRecord(FScorecardTally& Tally, const FString& OutDirectory, const FString& FileName, const TSharedRef<FJsonObject>& Record)
{
	const FString FilePath = FPaths::Combine(OutDirectory, FileName);
	if (WriteJson(Record, FilePath) == EFileWrite::Written)
	{
		Tally.Written.Add(MakeShared<FJsonValueString>(FileName));
		++Tally.GraphCount;
		return;
	}
	UE_LOG(LogGraphFormatter, Error, TEXT("Scorecard: could not write %s"), *FilePath);
	Tally.WriteFailed.Add(MakeShared<FJsonValueString>(FileName));
}

void ScoreGraph(const FScorecardOptions& Options, const FScorecardAsset& Asset, UEdGraph& SourceGraph, FScorecardTally& Tally)
{
	const FGraphFormattingStyle GraphStyle = FGraphFormattingStyle::LoadForGraph(SourceGraph);
	if (GraphStyle.bDisableFormat) { return; }
	const TValueOrError<UEdGraph*, FString> Found = K2::FindCopiedGraph(Asset.Working, Asset.Source, SourceGraph);
	if (Found.HasError())
	{
		UE_LOG(LogGraphFormatter, Warning, TEXT("Scorecard: %s; skipped"), *Found.GetError());
		++Tally.GraphsUnmatched;
		return;
	}
	UEdGraph* Graph = Found.GetValue();
	const FGraphFormattingStyle::FScopedStyleSource StyleSource(*Graph, SourceGraph);
	const FScorecardGraph Context{ Options, Asset, SourceGraph, *Graph, WireRoutingFor(Options, GraphStyle) };
	const TSharedPtr<FJsonObject> Record = RecordGraph(Context, GraphStyle.CellSize);
	if (!Record.IsValid()) { return; }
	const FString Stem = SanitizeFileName(Asset.Source.GetName() + TEXT("__") + SourceGraph.GetName());
	const FString FileName = ClaimFileName(Tally, Stem, SourceGraph);
	WriteRecord(Tally, Options.OutDirectory, FileName, Record.ToSharedRef());
}

[[nodiscard]]
bool IsScoredGraph(const UEdGraph* SourceGraph)
{
	return SourceGraph != nullptr && !FBlueprintEditorUtils::IsGraphIntermediate(SourceGraph)
		&& !SourceGraph->GetName().EndsWith(TEXT("_MERGED"));
}

[[nodiscard]]
UBlueprint* BlueprintOfAsset(UObject* Loaded)
{
	if (const UWorld* World = Cast<UWorld>(Loaded); World != nullptr && World->PersistentLevel != nullptr)
	{
		return World->PersistentLevel->GetLevelScriptBlueprint(true);
	}
	return Cast<UBlueprint>(Loaded);
}

[[nodiscard]]
EAssetOutcome ScoreWorkingCopy(
	const FScorecardOptions& Options, const FString& ObjectPath, UBlueprint& Source, FScorecardTally& Tally
)
{
	const K2::FScopedIsolatedUndoBuffer UndoIsolation;
	if (UndoIsolation.GetIsolation() == K2::EUndoIsolation::Unavailable)
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("Scorecard: an editor transaction is open; %s skipped"), *ObjectPath);
		return EAssetOutcome::Skipped;
	}
	const TStrongObjectPtr<UBlueprint> Working(K2::DuplicateBlueprintKeepingName(Source, TEXT("Scorecard")));
	if (!Working.IsValid()) { return EAssetOutcome::Skipped; }
	const FScorecardAsset Asset{ ObjectPath, Source, *Working.Get() };
	TArray<UEdGraph*> SourceGraphs;
	Source.GetAllGraphs(SourceGraphs);
	for (UEdGraph* SourceGraph : SourceGraphs)
	{
		if (IsScoredGraph(SourceGraph)) { ScoreGraph(Options, Asset, *SourceGraph, Tally); }
	}
	return EAssetOutcome::Scored;
}

[[nodiscard]]
EAssetOutcome ScoreAsset(const FScorecardOptions& Options, const FString& ObjectPath, FScorecardTally& Tally)
{
	UObject* Loaded = LoadObject<UObject>(nullptr, *ObjectPath);
	const TStrongObjectPtr<UBlueprint> Source(BlueprintOfAsset(Loaded));
	if (!Source.IsValid())
	{
		if (Cast<UWorld>(Loaded) != nullptr) { return EAssetOutcome::Skipped; }
		UE_LOG(LogGraphFormatter, Warning, TEXT("Scorecard: could not load %s"), *ObjectPath);
		++Tally.LoadFailed;
		return EAssetOutcome::Skipped;
	}
	return ScoreWorkingCopy(Options, ObjectPath, *Source.Get(), Tally);
}

[[nodiscard]]
FScorecardTally ScoreAssets(const FScorecardOptions& Options, const TArray<FString>& ObjectPaths)
{
	FScorecardTally Tally;
	for (int32 AssetIndex = 0; AssetIndex < ObjectPaths.Num(); ++AssetIndex)
	{
		const FString& ObjectPath = ObjectPaths[AssetIndex];
		if (AssetIndex > 0 && AssetIndex % AssetsPerGarbageCollection == 0)
		{
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		}
		if (ScoreAsset(Options, ObjectPath, Tally) == EAssetOutcome::Scored)
		{
			UE_LOG(LogGraphFormatter, Display, TEXT("Scorecard: %d/%d %s"), AssetIndex + 1, ObjectPaths.Num(), *ObjectPath);
		}
	}
	return Tally;
}

[[nodiscard]]
TArray<TSharedPtr<FJsonValue>> StringValues(const TArray<FString>& Strings)
{
	TArray<TSharedPtr<FJsonValue>> Values;
	for (const FString& Text : Strings)
	{
		Values.Add(MakeShared<FJsonValueString>(Text));
	}
	return Values;
}

void AddManifestSettings(FJsonObject& Manifest, const FScorecardOptions& Options, const FGraphFormattingStyle& ProjectStyle)
{
	Manifest.SetNumberField(TEXT("schema"), SchemaVersion);
	Manifest.SetStringField(TEXT("created"), FDateTime::UtcNow().ToIso8601());
	Manifest.SetStringField(TEXT("rules"), Options.Rules);
	Manifest.SetBoolField(TEXT("route_wires"), IsRoutingWires(Options, ProjectStyle));
	Manifest.SetStringField(TEXT("mode"), Options.Mode == EScorecardMode::Preserve ? TEXT("preserve") : TEXT("canonical"));
	Manifest.SetBoolField(TEXT("event_group_data_flow_shifts_right"), ProjectStyle.bEventGroupDataFlowShiftsRight);
	Manifest.SetStringField(
		TEXT("geometry"),
		Options.Geometry == EScorecardGeometry::Detached
			? TEXT("detached: panel-free node widgets prepassed at 1:1, persisted positions")
			: TEXT("persisted: saved NodeWidth/NodeHeight or 160x80 fallback")
	);
	Manifest.SetNumberField(TEXT("cell"), ProjectStyle.CellSize);
	Manifest.SetNumberField(TEXT("grid_rule_period"), FAppStyle::GetFloat(TEXT("Graph.Panel.GridRulePeriod")));
	Manifest.SetNumberField(TEXT("snap_grid"), SNodePanel::GetSnapGridSize());
	Manifest.SetNumberField(TEXT("routing_budget"), ProjectStyle.WorkBudgetPerPass);
	Manifest.SetNumberField(TEXT("max_reroutes_per_wire"), ProjectStyle.MaxReroutesPerWire);
	Manifest.SetStringField(TEXT("style"), ProjectStyle.SourcePath);
}

void AddManifestCounts(FJsonObject& Manifest, const FScorecardAssets& Assets, const FScorecardTally& Tally)
{
	Manifest.SetNumberField(TEXT("assets"), Assets.ObjectPaths.Num());
	Manifest.SetNumberField(TEXT("listed"), Assets.Listed.Num());
	Manifest.SetNumberField(TEXT("skipped_not_graph"), Assets.SkippedNotGraph);
	Manifest.SetNumberField(TEXT("load_failed"), Tally.LoadFailed);
	Manifest.SetArrayField(TEXT("skipped_missing"), StringValues(Assets.SkippedMissing));
	Manifest.SetNumberField(TEXT("graphs_unmatched"), Tally.GraphsUnmatched);
	Manifest.SetArrayField(TEXT("renamed_files"), Tally.Renamed);
	Manifest.SetNumberField(TEXT("write_failed"), Tally.WriteFailed.Num());
	Manifest.SetArrayField(TEXT("write_failed_files"), Tally.WriteFailed);
	Manifest.SetArrayField(TEXT("graphs"), Tally.Written);
}

void WriteManifest(
	const FScorecardOptions& Options,
	const FScorecardAssets& Assets,
	const FScorecardTally& Tally,
	const FGraphFormattingStyle& ProjectStyle
)
{
	const TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
	AddManifestSettings(*Manifest, Options, ProjectStyle);
	AddManifestCounts(*Manifest, Assets, Tally);
	if (WriteJson(Manifest, FPaths::Combine(Options.OutDirectory, TEXT("manifest.json"))) == EFileWrite::Failed)
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("Scorecard: could not write the manifest to %s"), *Options.OutDirectory);
	}
}

void ReportScorecardDone(const FScorecardOptions& Options, const FScorecardAssets& Assets, const FScorecardTally& Tally)
{
	UE_LOG(
		LogGraphFormatter,
		Display,
		TEXT("Scorecard: wrote %d graph(s) from %d asset(s) to %s"),
		Tally.GraphCount,
		Assets.ObjectPaths.Num(),
		*Options.OutDirectory
	);
	if (Tally.WriteFailed.IsEmpty()) { return; }
	UE_LOG(
		LogGraphFormatter,
		Error,
		TEXT("Scorecard: %d graph file(s) could not be written; see write_failed_files in the manifest"),
		Tally.WriteFailed.Num()
	);
}

void RunScorecard(const TArray<FString>& Arguments)
{
	// WORKAROUND: -ExecCmds passes a trailing ";Quit" to this command; honour it after the run.
	FString Line = FString::Join(Arguments, TEXT(" "));
	const EQuitWhenDone QuitWhenDone = SplitQuitSuffix(Line);
	ON_SCOPE_EXIT
	{
		if (QuitWhenDone == EQuitWhenDone::Quit)
		{
			FPlatformMisc::RequestExit(false, TEXT("GraphFormatter.Scorecard"));
		}
	};
	FScorecardOptions Options = ParseScorecardOptions(Line);
	if (Options.OutDirectory.IsEmpty())
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("GraphFormatter.Scorecard: Out=<directory> is required."));
		return;
	}
	Options.OutDirectory = FPaths::ConvertRelativePathToFull(Options.OutDirectory);
	IFileManager::Get().MakeDirectory(*Options.OutDirectory, true);
	const TOptional<FScorecardAssets> Assets = CollectScorecardAssets(Options);
	if (!Assets.IsSet()) { return; }
	const FGraphFormattingStyle::FScopedRuleOverride ModeOverride(ModeRulesFor(Options));
	const FGraphFormattingStyle::FScopedRuleOverride Override(Options.Rules);
	const FGraphFormattingStyle ProjectStyle = FGraphFormattingStyle::Load();
	if (!ProjectStyle.bIsValid)
	{
		UE_LOG(
			LogGraphFormatter,
			Error,
			TEXT("Scorecard: the style with these rules is invalid; nothing was measured. %s"),
			*FString::Join(ProjectStyle.Diagnostics, TEXT(" | "))
		);
		return;
	}
	const FScorecardTally Tally = ScoreAssets(Options, Assets->ObjectPaths);
	WriteManifest(Options, Assets.GetValue(), Tally, ProjectStyle);
	ReportScorecardDone(Options, Assets.GetValue(), Tally);
}

// WORKAROUND: -ExecCmds runs before Graph.Panel.GridRulePeriod and snap size are ready; wait a few ticks.
void ScheduleScorecard(const TArray<FString>& Arguments)
{
	constexpr int32 FramesToWait = 30;
	constexpr int32 FramesBeforeGivingUp = 600;
	TSharedRef<int32> FramesLeft = MakeShared<int32>(FramesToWait);
	TSharedRef<int32> FramesWaited = MakeShared<int32>(0);
	FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateLambda(
			[Arguments, FramesLeft, FramesWaited](float)
			{
				const bool bStyleReady = FAppStyle::GetFloat(TEXT("Graph.Panel.GridRulePeriod")) > 0.0f;
				if (--(*FramesLeft) > 0 || !bStyleReady)
				{
					if (++(*FramesWaited) < FramesBeforeGivingUp) { return true; }
					UE_LOG(LogGraphFormatter, Error, TEXT("Scorecard: the editor style never became ready; nothing was measured."));
					FString Line = FString::Join(Arguments, TEXT(" "));
					if (SplitQuitSuffix(Line) == EQuitWhenDone::Quit)
					{
						FPlatformMisc::RequestExit(false, TEXT("GraphFormatter.Scorecard"));
					}
					return false;
				}
				UE_LOG(
				LogGraphFormatter,
				Display,
				TEXT("Scorecard: grid rule period %.0f, snap %d"),
				FAppStyle::GetFloat(TEXT("Graph.Panel.GridRulePeriod")),
				SNodePanel::GetSnapGridSize()
			);
				RunScorecard(Arguments);
				return false;
			}
		)
	);
}

FAutoConsoleCommand ScorecardCommand(
	TEXT("GraphFormatter.Scorecard"),
	TEXT("Format transient copies of Blueprint graphs and write before/after geometry and metrics as JSON. ")
		TEXT("Out=<dir> [Paths=/Game/A+/Game/B] [Assets=/Game/X.X+...] [AssetsFile=<file>] [Rules=Rule=Value+...] ")
			TEXT("[Route=0|1] [Limit=N]"),
	FConsoleCommandWithArgsDelegate::CreateStatic(&ScheduleScorecard)
);
} // namespace

TSharedRef<FJsonObject> ExportGraphState(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot* Geometry)
{ return CaptureState(Graph, Geometry); }

TSharedRef<FJsonObject> ExportFormatResult(const K2::FK2FormatResult& Result) { return ResultToJson(Result); }

EFileWrite WriteGraphRecord(const TSharedRef<FJsonObject>& Record, const FString& Path)
{ return WriteJson(Record, Path); }
} // namespace GraphFormatter::Scorecard
