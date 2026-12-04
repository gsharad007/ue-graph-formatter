/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See LICENSE in the plugin root for license information.
 *--------------------------------------------------------------------------------------------*/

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

/**
 * GraphFormatter.Scorecard formats transient copies of Blueprint graphs and writes the geometry
 * before and after, the format result, a second-pass stability check, and the benchmark metrics to
 * JSON for Tools/Scorecard. Source assets are never modified. Geometry is headless: node sizes come
 * from saved NodeWidth/NodeHeight or the formatter's fallback, exactly as the corpus tests measure.
 *
 *   GraphFormatter.Scorecard Out=<dir> [Paths=/Game/A+/Game/B] [Assets=/Game/X.X+...]
 *                            [AssetsFile=<file with one object path per line>]
 *                            [Rules=Rule=Value+Rule=Value] [Route=0|1] [Limit=N]
 *
 * Listed assets that are not Blueprints or worlds are skipped from the asset registry without
 * loading; a world contributes its level script Blueprint.
 *
 * Lists use '+' because -ExecCmds splits on ',' and ';'; values must not contain spaces.
 */
namespace GraphFormatter::Scorecard
{
namespace
{
constexpr double FallbackNodeWidth = 160.0;
constexpr double FallbackNodeHeight = 80.0;
constexpr double FallbackPinTop = 32.0;
constexpr double FallbackPinPitch = 24.0;
constexpr int32 SchemaVersion = 1;

/** Sizes and pin offsets for the graph being captured; null measures with saved sizes or 160x80. */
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
bool TryAverageLinkedAnchor(const UEdGraphPin& Pin, FVector2D& OutAverage)
{
	FVector2D Sum = FVector2D::ZeroVector;
	int32 Count = 0;
	for (const UEdGraphPin* Linked : Pin.LinkedTo)
	{
		if (Linked == nullptr) { continue; }
		Sum += ResolvePinAnchor(*Linked);
		++Count;
	}
	if (Count == 0) { return false; }
	OutAverage = Sum / static_cast<double>(Count);
	return true;
}

[[nodiscard]]
bool ShouldReverseKnotTangent(const UEdGraphNode* Node)
{
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr || Knot->GetInputPin() == nullptr || Knot->GetOutputPin() == nullptr) { return false; }
	FVector2D Left;
	FVector2D Right;
	const bool bLeft = TryAverageLinkedAnchor(*Knot->GetInputPin(), Left);
	const bool bRight = TryAverageLinkedAnchor(*Knot->GetOutputPin(), Right);
	if (bLeft && bRight) { return Right.X < Left.X; }
	const FVector2D Center = ResolvePinAnchor(*Knot->GetOutputPin());
	if (bLeft) { return Center.X < Left.X; }
	return bRight && Right.X < Center.X;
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
TSharedRef<FJsonObject> CaptureState(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot* Geometry)
{
	const FScopedMeasuredGeometry Scoped(Geometry);
	TArray<TSharedPtr<FJsonValue>> Nodes;
	TArray<TSharedPtr<FJsonValue>> Wires;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = Pointer.Get();
		if (Node == nullptr) { continue; }
		const bool bGenerated = K2::FK2RerouteRouter::IsGeneratedRerouteNode(Node);
		const FString Kind = ClassifyNode(*Node);
		const FVector2D Size = Kind == TEXT("comment")
								 ? FVector2D(static_cast<double>(Node->NodeWidth), static_cast<double>(Node->NodeHeight))
								 : ResolveNodeSize(*Node);
		TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
		Record->SetStringField(TEXT("id"), NodeIdentity(*Node));
		Record->SetStringField(TEXT("name"), Node->GetName());
		Record->SetStringField(TEXT("class"), Node->GetClass()->GetName());
		Record->SetStringField(TEXT("title"), Node->GetNodeTitle(ENodeTitleType::ListView).ToString());
		Record->SetStringField(TEXT("kind"), Kind);
		Record->SetBoolField(TEXT("stacked_input"), K2::IsStackedInputSource(*Node));
		Record->SetBoolField(TEXT("generated"), bGenerated);
		Record->SetNumberField(TEXT("x"), Node->NodePosX);
		Record->SetNumberField(TEXT("y"), Node->NodePosY);
		Record->SetNumberField(TEXT("w"), Size.X);
		Record->SetNumberField(TEXT("h"), Size.Y);
		if (Kind == TEXT("entry")) { Record->SetStringField(TEXT("entry"), DescribeEntry(*Node, Graph)); }
		Nodes.Add(MakeShared<FJsonValueObject>(Record));

		if (bGenerated) { continue; }
		for (const UEdGraphPin* Output : Node->Pins)
		{
			if (Output == nullptr || Output->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* Linked : Output->LinkedTo)
			{
				if (Linked == nullptr) { continue; }
				TSet<const UEdGraphPin*> Traversal;
				TArray<FVector2D> Waypoints;
				TArray<FLogicalPath> Paths;
				ResolveLogicalPaths(*Linked, Traversal, Waypoints, Paths);
				for (const FLogicalPath& Path : Paths)
				{
					const UEdGraphNode* Target = Path.Target != nullptr ? Path.Target->GetOwningNodeUnchecked() : nullptr;
					if (Target == nullptr || Path.Target->Direction != EGPD_Input) { continue; }
					TArray<FVector2D> Logical;
					Logical.Add(ResolvePinAnchor(*Output));
					Logical.Append(Path.Waypoints);
					Logical.Add(ResolvePinAnchor(*Path.Target));
					const bool bExecution = IsExecutionPin(*Output) && IsExecutionPin(*Path.Target);
					TSharedRef<FJsonObject> WireRecord = MakeShared<FJsonObject>();
					WireRecord->SetStringField(TEXT("from"), NodeIdentity(*Node));
					WireRecord->SetStringField(TEXT("to"), NodeIdentity(*Target));
					WireRecord->SetStringField(TEXT("from_pin"), Output->PinName.ToString());
					WireRecord->SetStringField(TEXT("to_pin"), Path.Target->PinName.ToString());
					WireRecord->SetBoolField(TEXT("exec"), bExecution);
					WireRecord->SetBoolField(TEXT("input"), K2::IsInputWire(*Output, *Path.Target));
					WireRecord->SetBoolField(
						TEXT("primary"),
						bExecution && IsPreferredExecutionPin(*Output) && IsPreferredExecutionPin(*Path.Target)
					);
					WireRecord->SetNumberField(TEXT("knots"), Path.Waypoints.Num());
					WireRecord->SetArrayField(TEXT("logical"), PointArray(Logical));
					WireRecord->SetArrayField(
						TEXT("points"),
						PointArray(
							K2::FK2RerouteRouter::BuildRenderedPolyline(
								Logical, ShouldReverseKnotTangent(Node), ShouldReverseKnotTangent(Target)
							)
						)
					);
					Wires.Add(MakeShared<FJsonValueObject>(WireRecord));
				}
			}
		}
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
bool BuildScope(UEdGraph& Graph, TSet<UEdGraphNode*>& OutScope)
{
	OutScope.Reset();
	int32 RealNodes = 0;
	if (Cast<UEdGraphSchema_K2>(Graph.GetSchema()) == nullptr) { return false; }
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		if (Node == nullptr) { continue; }
		if (!Node->IsA<UEdGraphNode_Comment>() && !Node->IsA<UK2Node>()) { return false; }
		OutScope.Add(Node);
		RealNodes += Node->IsA<UK2Node>() ? 1 : 0;
	}
	return RealNodes >= 2;
}

TAutoConsoleVariable<int32> CVarCollapseUserReroutes(
	TEXT("GraphFormatter.Experiment.CollapseUserReroutes"),
	0,
	TEXT("Scorecard only: before formatting the transient copy, replace user reroute nets by direct links ")
		TEXT("from their source pins to their reader pins. 0: off; 1: every net; 2: nets with one source and one ")
			TEXT("reader; 3: nets with one reader.")
);

/** Replaces user reroute nets with direct links; returns the number of knots removed. */
int32 CollapseUserReroutes(UEdGraph& Graph, const int32 Mode)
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
	TSet<UK2Node_Knot*> Visited;
	int32 Removed = 0;
	for (UK2Node_Knot* Start : Knots)
	{
		if (Visited.Contains(Start)) { continue; }
		TArray<UK2Node_Knot*> Net;
		TArray<UK2Node_Knot*> Pending{ Start };
		Visited.Add(Start);
		TArray<UEdGraphPin*> Sources;
		TArray<UEdGraphPin*> Readers;
		bool bKeep = false;
		while (!Pending.IsEmpty())
		{
			UK2Node_Knot* Knot = Pending.Pop(EAllowShrinking::No);
			Net.Add(Knot);
			bKeep |= !Knot->NodeComment.IsEmpty() || K2::FK2RerouteRouter::IsGeneratedRerouteNode(Knot);
			for (UEdGraphPin* Pin : { Knot->GetInputPin(), Knot->GetOutputPin() })
			{
				for (UEdGraphPin* Linked : Pin->LinkedTo)
				{
					UK2Node_Knot* Other = Linked != nullptr ? Cast<UK2Node_Knot>(Linked->GetOwningNode()) : nullptr;
					if (Other != nullptr)
					{
						if (!Visited.Contains(Other))
						{
							Visited.Add(Other);
							Pending.Add(Other);
						}
					}
					else if (Linked != nullptr) { (Pin == Knot->GetInputPin() ? Sources : Readers).AddUnique(Linked); }
				}
			}
		}
		if (bKeep || Sources.IsEmpty() || Readers.IsEmpty() || (Sources.Num() > 1 && Readers.Num() > 1)) { continue; }
		if ((Mode == 2 && (Sources.Num() > 1 || Readers.Num() > 1)) || (Mode == 3 && Readers.Num() > 1)) { continue; }
		for (UK2Node_Knot* Knot : Net)
		{
			Knot->BreakAllNodeLinks();
			Graph.RemoveNode(Knot);
			++Removed;
		}
		for (UEdGraphPin* Source : Sources)
		{
			for (UEdGraphPin* Reader : Readers)
			{
				if (!Source->LinkedTo.Contains(Reader)) { Source->MakeLinkTo(Reader, false); }
			}
		}
	}
	return Removed;
}

[[nodiscard]]
UEdGraph* FindDuplicatedGraph(UBlueprint& Duplicate, const UEdGraph& Source)
{
	TArray<UEdGraph*> Graphs;
	Duplicate.GetAllGraphs(Graphs);
	for (UEdGraph* Candidate : Graphs)
	{
		if (Candidate != nullptr
			&& ((Source.GraphGuid.IsValid() && Candidate->GraphGuid == Source.GraphGuid)
				|| (Candidate->GetFName() == Source.GetFName() && Candidate->GetClass() == Source.GetClass())))
		{
			return Candidate;
		}
	}
	return nullptr;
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
bool WriteJson(const TSharedRef<FJsonObject>& Json, const FString& Path)
{
	FString Text;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
	return FJsonSerializer::Serialize(Json, Writer)
		&& FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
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

void RunScorecard(const TArray<FString>& Arguments)
{
	// WORKAROUND: -ExecCmds does not split on ';', so a launcher's trailing ";Quit" reaches this
	// command. Cut it off the arguments and honour it after the run.
	FString Line = FString::Join(Arguments, TEXT(" "));
	bool bQuitWhenDone = false;
	if (int32 Separator = INDEX_NONE; Line.FindChar(TEXT(';'), Separator))
	{
		bQuitWhenDone = Line.Mid(Separator + 1).TrimStartAndEnd().Equals(TEXT("Quit"), ESearchCase::IgnoreCase);
		Line.LeftInline(Separator);
	}
	ON_SCOPE_EXIT
	{
		if (bQuitWhenDone) { FPlatformMisc::RequestExit(false, TEXT("GraphFormatter.Scorecard")); }
	};
	FString OutDirectory;
	FString PathsValue;
	FString AssetsValue;
	FString AssetsFile;
	FString RulesValue;
	FString GeometryValue = TEXT("detached");
	FString ModeValue = TEXT("canonical");
	int32 Limit = 0;
	int32 RouteOverride = -1;
	int32 RoutingBudget = 1000000;
	FParse::Value(*Line, TEXT("Out="), OutDirectory, false);
	FParse::Value(*Line, TEXT("Paths="), PathsValue, false);
	FParse::Value(*Line, TEXT("Assets="), AssetsValue, false);
	FParse::Value(*Line, TEXT("AssetsFile="), AssetsFile, false);
	FParse::Value(*Line, TEXT("Rules="), RulesValue, false);
	FParse::Value(*Line, TEXT("Limit="), Limit);
	FParse::Value(*Line, TEXT("Route="), RouteOverride);
	FParse::Value(*Line, TEXT("RoutingBudget="), RoutingBudget);
	FParse::Value(*Line, TEXT("Geometry="), GeometryValue);
	FParse::Value(*Line, TEXT("Mode="), ModeValue);
	const bool bPreserveMode = ModeValue == TEXT("preserve");
	const bool bDetachedGeometry = GeometryValue != TEXT("persisted");
	if (OutDirectory.IsEmpty())
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("GraphFormatter.Scorecard: Out=<directory> is required."));
		return;
	}
	OutDirectory = FPaths::ConvertRelativePathToFull(OutDirectory);
	IFileManager::Get().MakeDirectory(*OutDirectory, true);
	const FString Rules = RulesValue.Replace(TEXT("+"), TEXT("\n"));

	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TArray<FString> Listed = SplitList(AssetsValue);
	if (!AssetsFile.IsEmpty())
	{
		TArray<FString> FileLines;
		if (!FFileHelper::LoadFileToStringArray(FileLines, *AssetsFile))
		{
			UE_LOG(LogGraphFormatter, Error, TEXT("GraphFormatter.Scorecard: could not read AssetsFile=%s"), *AssetsFile);
			return;
		}
		for (FString& FileLine : FileLines)
		{
			FileLine.TrimStartAndEndInline();
			if (!FileLine.IsEmpty()) { Listed.AddUnique(FileLine); }
		}
	}
	TArray<FString> ObjectPaths;
	TArray<FString> SkippedMissing;
	int32 SkippedNotGraph = 0;
	if (!Listed.IsEmpty())
	{
		TArray<FString> Files;
		for (const FString& Path : Listed)
		{
			FString File;
			const FString Package = FPackageName::ObjectPathToPackageName(Path);
			if (FPackageName::DoesPackageExist(Package, &File)) { Files.Add(File); }
		}
		Registry.ScanFilesSynchronous(Files);
		for (const FString& Path : Listed)
		{
			const FAssetData Data = Registry.GetAssetByObjectPath(FSoftObjectPath(Path));
			if (!Data.IsValid()) { SkippedMissing.Add(Path); }
			else if (Data.IsInstanceOf(UBlueprint::StaticClass()) || Data.IsInstanceOf(UWorld::StaticClass()))
			{
				ObjectPaths.AddUnique(Path);
			}
			else
			{
				++SkippedNotGraph;
			}
		}
	}
	if (!PathsValue.IsEmpty())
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
	ObjectPaths.Sort();
	if (Limit > 0 && ObjectPaths.Num() > Limit) { ObjectPaths.SetNum(Limit); }

	// WORKAROUND: a headless editor leaves the config-backed settings at zero, so pin the values the
	// Blueprint corpus tests use; the project .graphformatter still supplies the layout policy.
	// Loading Blueprints can run garbage collection, so every object this loop reads is held strongly.
	const TStrongObjectPtr<UFormatterSettings> Settings(NewObject<UFormatterSettings>(GetTransientPackage()));
	Settings->bEnableK2Formatter = true;
	// As the corpus does: the project .graphformatter pins Canonical Reflow, so Preserve runs without it.
	Settings->bUseProjectFormattingStyle = !bPreserveMode;
	Settings->bEnableHybridGridSnap = true;
	Settings->K2LayoutMode = bPreserveMode ? EGraphFormatterK2LayoutMode::PreserveHumanLayout
										   : EGraphFormatterK2LayoutMode::FullReflow;
	Settings->K2LayoutCellSize = 128;
	Settings->K2OrderingSweeps = 8;
	Settings->K2RoutingPlanningWorkBudget = FMath::Clamp(RoutingBudget, 1000, 100000000);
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
	const FGraphFormattingStyle::FScopedRuleOverride Override(Rules);
	const FGraphFormattingStyle ProjectStyle = FGraphFormattingStyle::Load(*Settings);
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
	const bool bRouteWires = RouteOverride >= 0 ? RouteOverride != 0 : ProjectStyle.bRouteWiresOnFormat;
	const auto MeasureGraph = [bDetachedGeometry](const UEdGraph& Target)
	{
		K2::FGraphGeometrySnapshot Snapshot = bDetachedGeometry ? K2::FGraphGeometrySnapshot::CaptureDetached(Target)
																: K2::FGraphGeometrySnapshot();
		Snapshot.Status = K2::EGraphGeometrySnapshotStatus::Ready;
		return Snapshot;
	};

	TArray<TSharedPtr<FJsonValue>> Written;
	TSet<FString> UsedFileNames;
	int32 GraphCount = 0;
	int32 LoadFailed = 0;
	for (int32 AssetIndex = 0; AssetIndex < ObjectPaths.Num(); ++AssetIndex)
	{
		const FString& ObjectPath = ObjectPaths[AssetIndex];
		if (AssetIndex > 0 && AssetIndex % 25 == 0) { CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS); }
		UObject* Loaded = LoadObject<UObject>(nullptr, *ObjectPath);
		UBlueprint* LoadedBlueprint = Cast<UBlueprint>(Loaded);
		if (const UWorld* World = Cast<UWorld>(Loaded); World != nullptr && World->PersistentLevel != nullptr)
		{
			LoadedBlueprint = World->PersistentLevel->GetLevelScriptBlueprint(true);
		}
		const TStrongObjectPtr<UBlueprint> Source(LoadedBlueprint);
		if (!Source.IsValid())
		{
			if (Cast<UWorld>(Loaded) == nullptr)
			{
				UE_LOG(LogGraphFormatter, Warning, TEXT("Scorecard: could not load %s"), *ObjectPath);
				++LoadFailed;
			}
			continue;
		}
		const TStrongObjectPtr<UBlueprint> Working(K2::DuplicateBlueprintKeepingName(*Source.Get(), TEXT("Scorecard")));
		if (!Working.IsValid()) { continue; }

		TArray<UEdGraph*> SourceGraphs;
		Source->GetAllGraphs(SourceGraphs);
		for (UEdGraph* SourceGraph : SourceGraphs)
		{
			if (SourceGraph == nullptr || FBlueprintEditorUtils::IsGraphIntermediate(SourceGraph)
				|| SourceGraph->GetName().EndsWith(TEXT("_MERGED")))
			{
				continue;
			}
			if (FGraphFormattingStyle::LoadForGraph(*Settings, *SourceGraph).bDisableFormat) { continue; }
			UEdGraph* Graph = FindDuplicatedGraph(*Working, *SourceGraph);
			TSet<UEdGraphNode*> Scope;
			if (Graph == nullptr || !BuildScope(*Graph, Scope)) { continue; }

			TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
			Record->SetNumberField(TEXT("schema"), SchemaVersion);
			Record->SetStringField(TEXT("asset"), ObjectPath);
			Record->SetStringField(TEXT("graph"), SourceGraph->GetName());
			Record->SetStringField(TEXT("rules"), Rules);
			Record->SetBoolField(TEXT("route_wires"), bRouteWires);
			Record->SetNumberField(TEXT("cell"), Settings->K2LayoutCellSize);
			const K2::FGraphGeometrySnapshot Geometry = MeasureGraph(*Graph);
			Record->SetObjectField(TEXT("before"), CaptureState(*Graph, &Geometry));
			const Benchmark::FGraphBenchmarkBaseline Baseline = Benchmark::CaptureBaseline(*Graph);
			Record->SetObjectField(
				TEXT("benchmark_before"), MetricsToJson(Benchmark::MeasureGraphQuality(*Graph, Geometry, Baseline, 16.0))
			);

			K2::FGraphGeometrySnapshot FormatGeometry = Geometry;
			if (const int32 CollapseMode = CVarCollapseUserReroutes.GetValueOnAnyThread();
				CollapseMode != 0 && CollapseUserReroutes(*Graph, CollapseMode) > 0)
			{
				if (!BuildScope(*Graph, Scope)) { continue; }
				FormatGeometry = MeasureGraph(*Graph);
			}
			const double FormatStart = FPlatformTime::Seconds();
			const K2::FK2FormatResult First =
				K2::FK2GraphFormatter::Format(*Graph, FormatGeometry, Scope, bRouteWires, *Settings);
			Record->SetNumberField(TEXT("format_seconds"), FPlatformTime::Seconds() - FormatStart);
			Record->SetObjectField(TEXT("result"), ResultToJson(First));
			Record->SetObjectField(TEXT("after"), CaptureState(*Graph, &FormatGeometry));

			// When the gate rejected or trimmed the full layout, show what it proposed: a fresh copy of
			// the source graph with the candidate positions applied, without routing.
			bool bCandidateDiffers = false;
			for (const TObjectPtr<UEdGraphNode>& Pointer : Graph->Nodes)
			{
				const UEdGraphNode* Node = Pointer.Get();
				const FVector2D* Candidate = Node != nullptr ? First.PrimaryCandidatePositions.Find(Node->GetFName())
															 : nullptr;
				bCandidateDiffers |= Candidate != nullptr
								  && (FMath::RoundToInt(Candidate->X) != Node->NodePosX
									  || FMath::RoundToInt(Candidate->Y) != Node->NodePosY);
			}
			if (bCandidateDiffers)
			{
				const TStrongObjectPtr<UBlueprint> CandidateCopy(
					K2::DuplicateBlueprintKeepingName(*Source.Get(), TEXT("ScorecardCandidate"))
				);
				if (UEdGraph* CandidateGraph = CandidateCopy.IsValid() ? FindDuplicatedGraph(*CandidateCopy, *SourceGraph)
																	   : nullptr)
				{
					for (const TObjectPtr<UEdGraphNode>& Pointer : CandidateGraph->Nodes)
					{
						UEdGraphNode* Node = Pointer.Get();
						if (const FVector2D* Candidate =
								Node != nullptr ? First.PrimaryCandidatePositions.Find(Node->GetFName()) : nullptr)
						{
							Node->NodePosX = FMath::RoundToInt(Candidate->X);
							Node->NodePosY = FMath::RoundToInt(Candidate->Y);
						}
					}
					const K2::FGraphGeometrySnapshot CandidateGeometry = MeasureGraph(*CandidateGraph);
					Record->SetObjectField(TEXT("candidate"), CaptureState(*CandidateGraph, &CandidateGeometry));
				}
			}
			Record->SetObjectField(
				TEXT("benchmark_after"), MetricsToJson(Benchmark::MeasureGraphQuality(*Graph, Geometry, Baseline, 16.0))
			);

			TSet<UEdGraphNode*> SecondScope;
			if (BuildScope(*Graph, SecondScope))
			{
				const K2::FGraphGeometrySnapshot SecondGeometry = MeasureGraph(*Graph);
				const K2::FK2FormatResult Second =
					K2::FK2GraphFormatter::Format(*Graph, SecondGeometry, SecondScope, bRouteWires, *Settings);
				Record->SetObjectField(TEXT("second_pass"), ResultToJson(Second));
				const K2::FGraphGeometrySnapshot SecondStateGeometry = MeasureGraph(*Graph);
				Record->SetObjectField(TEXT("second"), CaptureState(*Graph, &SecondStateGeometry));
			}

			const FString Stem = SanitizeFileName(Source->GetName() + TEXT("__") + SourceGraph->GetName());
			FString FileName = Stem + TEXT(".json");
			for (int32 Suffix = 2; UsedFileNames.Contains(FileName); ++Suffix)
			{
				FileName = FString::Printf(TEXT("%s__%d.json"), *Stem, Suffix);
			}
			UsedFileNames.Add(FileName);
			if (WriteJson(Record, FPaths::Combine(OutDirectory, FileName)))
			{
				Written.Add(MakeShared<FJsonValueString>(FileName));
				++GraphCount;
			}
		}

		UE_LOG(LogGraphFormatter, Display, TEXT("Scorecard: %d/%d %s"), AssetIndex + 1, ObjectPaths.Num(), *ObjectPath);
	}

	TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
	Manifest->SetNumberField(TEXT("schema"), SchemaVersion);
	Manifest->SetStringField(TEXT("created"), FDateTime::UtcNow().ToIso8601());
	Manifest->SetStringField(TEXT("rules"), Rules);
	Manifest->SetBoolField(TEXT("route_wires"), bRouteWires);
	Manifest->SetStringField(TEXT("mode"), bPreserveMode ? TEXT("preserve") : TEXT("canonical"));
	Manifest->SetBoolField(TEXT("shift_subsections_for_data_flow"), ProjectStyle.bShiftSubsectionsForDataFlow);
	Manifest->SetStringField(
		TEXT("geometry"),
		bDetachedGeometry ? TEXT("detached: panel-free node widgets prepassed at 1:1, persisted positions")
						  : TEXT("persisted: saved NodeWidth/NodeHeight or 160x80 fallback")
	);
	Manifest->SetNumberField(TEXT("cell"), Settings->K2LayoutCellSize);
	Manifest->SetNumberField(TEXT("grid_rule_period"), FAppStyle::GetFloat(TEXT("Graph.Panel.GridRulePeriod")));
	Manifest->SetNumberField(TEXT("snap_grid"), SNodePanel::GetSnapGridSize());
	Manifest->SetNumberField(TEXT("routing_budget"), Settings->K2RoutingPlanningWorkBudget);
	Manifest->SetNumberField(TEXT("max_knots_setting"), Settings->K2MaxGeneratedKnots);
	Manifest->SetStringField(TEXT("style"), ProjectStyle.SourcePath);
	Manifest->SetNumberField(TEXT("assets"), ObjectPaths.Num());
	Manifest->SetNumberField(TEXT("listed"), Listed.Num());
	Manifest->SetNumberField(TEXT("skipped_not_graph"), SkippedNotGraph);
	Manifest->SetNumberField(TEXT("load_failed"), LoadFailed);
	TArray<TSharedPtr<FJsonValue>> Missing;
	for (const FString& Path : SkippedMissing)
	{
		Missing.Add(MakeShared<FJsonValueString>(Path));
	}
	Manifest->SetArrayField(TEXT("skipped_missing"), Missing);
	Manifest->SetArrayField(TEXT("graphs"), Written);
	if (!WriteJson(Manifest, FPaths::Combine(OutDirectory, TEXT("manifest.json"))))
	{
		UE_LOG(LogGraphFormatter, Error, TEXT("Scorecard: could not write the manifest to %s"), *OutDirectory);
	}
	UE_LOG(
		LogGraphFormatter, Display, TEXT("Scorecard: wrote %d graph(s) from %d asset(s) to %s"), GraphCount, ObjectPaths.Num(), *OutDirectory
	);
}

// WORKAROUND: -ExecCmds runs on the first frame, before the editor style and grid settings the
// formatter reads (Graph.Panel.GridRulePeriod, snap size) are ready; measuring then yields garbage.
// Run after a few ticks instead.
void ScheduleScorecard(const TArray<FString>& Arguments)
{
	constexpr int32 FramesToWait = 30;
	TSharedRef<int32> FramesLeft = MakeShared<int32>(FramesToWait);
	FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateLambda(
			[Arguments, FramesLeft](float)
			{
				if (--(*FramesLeft) > 0 || FAppStyle::GetFloat(TEXT("Graph.Panel.GridRulePeriod")) <= 0.0f)
				{
					return true;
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

bool WriteGraphRecord(const TSharedRef<FJsonObject>& Record, const FString& Path) { return WriteJson(Record, Path); }
} // namespace GraphFormatter::Scorecard
