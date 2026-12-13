/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "Benchmark/ElkLayoutAdapter.h"

#include "Dom/JsonObject.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "FormatterSettings.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2RerouteRouter.h"
#include "K2Node_Knot.h"

#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Templates/ValueOrError.h"

namespace GraphFormatter::Benchmark
{
namespace ElkLayoutAdapterPrivate
{
constexpr double FallbackNodeWidth = 160.0;
constexpr double FallbackNodeHeight = 80.0;
constexpr double FallbackPinTop = 32.0;
constexpr double FallbackPinPitch = 24.0;
constexpr double PortExtent = 1.0;
constexpr double PointTolerance = 0.5;
constexpr int32 ExecutionEdgePriority = 1000;
constexpr int32 DataEdgePriority = 1;
constexpr int32 MinimumElkNodes = 2;
// WHY: estimate, not measured; it only has to exceed a normal elkjs run by a wide margin.
constexpr double DefaultElkTimeoutSeconds = 60.0;
constexpr float BoundedProcessPollSeconds = 0.01f;

TAutoConsoleVariable<float> CVarElkTimeoutSeconds(
	TEXT("GraphFormatter.ElkTimeoutSeconds"),
	static_cast<float>(DefaultElkTimeoutSeconds),
	TEXT("Seconds the Compare window waits for the elkjs Node.js process before stopping it. Values <= 0 use the default.")
);

enum class EPinOffsetSource : uint8
{
	Estimated,
	Measured,
};

enum class EElkFileLifetime : uint8
{
	DeleteAfterRun,
	Keep,
};

struct FElkPinOffset
{
	FVector2D Offset = FVector2D::ZeroVector;
	EPinOffsetSource Source = EPinOffsetSource::Estimated;
};

struct FElkNodeBinding
{
	FString Id;
	UEdGraphNode* Node = nullptr;
	FVector2D Size = FVector2D::ZeroVector;
	FVector2D ElkPosition = FVector2D::ZeroVector;
};

struct FElkEdgeBinding
{
	FString Id;
	UEdGraphPin* OutputPin = nullptr;
	UEdGraphPin* InputPin = nullptr;
	bool bExecution = false;
};

struct FElkProblem
{
	TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
	TArray<FElkNodeBinding> Nodes;
	TArray<FElkEdgeBinding> Edges;
	int32 SubmittedPorts = 0;
	int32 MeasuredPorts = 0;
};

struct FElkFiles
{
	FString Directory;
	FString Input;
	FString Output;
	FString ProcessLog;
	EElkFileLifetime Lifetime = EElkFileLifetime::DeleteAfterRun;
};

struct FElkResources
{
	FString Script;
	FString WorkingDirectory;
};

struct FElkSpacing
{
	double NodeNode = 0.0;
	double BetweenLayers = 0.0;
	double Components = 0.0;
	double EdgeNode = 0.0;
	double EdgeEdge = 0.0;
};

struct FElkOutputPositions
{
	TMap<FString, FVector2D> ById;
	FVector2D Minimum = FVector2D(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
};

struct FElkNodePlacement
{
	FVector2D Translation = FVector2D::ZeroVector;
	int32 PositionedNodes = 0;
};

struct FElkRoutePlan
{
	K2::FReroutePlan Plan;
	int32 EdgesWithRoutes = 0;
	int32 KnotLimitRejections = 0;
};

[[nodiscard]]
FVector2D RectSize(const FSlateRect& Rect) noexcept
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
bool IsKnotPin(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Owner = Pin.GetOwningNodeUnchecked();
	return Owner != nullptr && Owner->IsA<UK2Node_Knot>();
}

[[nodiscard]]
FVector2D EstimatePinOffset(const UEdGraphPin& Pin, const FVector2D NodeSize)
{
	if (IsKnotPin(Pin)) { return NodeSize * 0.5; }
	const double MaximumY = FMath::Max(FallbackPinTop, NodeSize.Y - FallbackPinPitch * 0.5);
	const double Y = FMath::Clamp(
		FallbackPinTop + static_cast<double>(DirectionOrdinal(Pin)) * FallbackPinPitch, FallbackPinTop, MaximumY
	);
	return FVector2D(Pin.Direction == EGPD_Input ? 0.0 : NodeSize.X, Y);
}

[[nodiscard]]
FElkPinOffset ResolvePinOffset(const UEdGraphPin& Pin, const FVector2D NodeSize, const K2::FGraphGeometrySnapshot& Geometry)
{
	if (const K2::FGraphPinGeometrySnapshot* PinGeometry = Geometry.FindPin(&Pin))
	{
		return FElkPinOffset{ PinGeometry->NodeOffset, EPinOffsetSource::Measured };
	}
	return FElkPinOffset{ EstimatePinOffset(Pin, NodeSize), EPinOffsetSource::Estimated };
}

[[nodiscard]]
FVector2D ResolvePinAnchor(const UEdGraphPin& Pin, const K2::FGraphGeometrySnapshot& Geometry)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return FVector2D::ZeroVector; }
	return FVector2D(Node->NodePosX, Node->NodePosY)
		 + ResolvePinOffset(Pin, ResolveNodeSize(*Node, Geometry), Geometry).Offset;
}

[[nodiscard]]
bool IsExecutionPin(const UEdGraphPin& Pin) noexcept
{ return Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }

[[nodiscard]]
FString NodeStableKey(const UEdGraphNode& Node)
{ return Node.NodeGuid.IsValid() ? Node.NodeGuid.ToString(EGuidFormats::Digits) : Node.GetPathName(); }

[[nodiscard]]
bool HasLinkedExecutionPin(const UEdGraphNode& Node, const EEdGraphPinDirection Direction)
{
	return Node.Pins.ContainsByPredicate(
		[Direction](const UEdGraphPin* Pin)
		{ return Pin != nullptr && Pin->Direction == Direction && IsExecutionPin(*Pin) && !Pin->LinkedTo.IsEmpty(); }
	);
}

void AddStringOption(const TSharedRef<FJsonObject>& Options, const TCHAR* Key, const FString& Value)
{ Options->SetStringField(Key, Value); }

void AddNumberOption(const TSharedRef<FJsonObject>& Options, const TCHAR* Key, const double Value)
{ Options->SetStringField(Key, FString::SanitizeFloat(Value)); }

[[nodiscard]]
double RoundUpToGrid(const double Value, const double GridSize) noexcept
{ return FMath::CeilToDouble(Value / GridSize) * GridSize; }

[[nodiscard]]
double Snap(const double Value, const double GridSize) noexcept
{ return FMath::RoundToDouble(Value / GridSize) * GridSize; }

[[nodiscard]]
double ElkGridSize(const UFormatterSettings& Settings)
{ return FMath::Max(1.0, static_cast<double>(Settings.K2LayoutCellSize)); }

[[nodiscard]]
FElkSpacing ElkSpacingFor(const UFormatterSettings& Settings)
{
	const double GridSize = ElkGridSize(Settings);
	FElkSpacing Spacing;
	Spacing.BetweenLayers =
		RoundUpToGrid(FMath::Max(static_cast<double>(Settings.K2HorizontalSpacing), GridSize) + GridSize, GridSize);
	Spacing.NodeNode = RoundUpToGrid(GridSize + GridSize, GridSize);
	Spacing.Components = RoundUpToGrid(GridSize * 2.0 + GridSize, GridSize);
	Spacing.EdgeNode = FMath::Max(static_cast<double>(Settings.K2ObstacleClearance), GridSize * 0.5);
	Spacing.EdgeEdge = FMath::Max(static_cast<double>(Settings.K2RoutingChannelSpacing), GridSize * 0.25);
	return Spacing;
}

void AddLayeredStrategyOptions(const TSharedRef<FJsonObject>& Options)
{
	AddStringOption(Options, TEXT("org.eclipse.elk.algorithm"), TEXT("layered"));
	AddStringOption(Options, TEXT("org.eclipse.elk.direction"), TEXT("RIGHT"));
	AddStringOption(Options, TEXT("org.eclipse.elk.edgeRouting"), TEXT("ORTHOGONAL"));
	AddStringOption(Options, TEXT("org.eclipse.elk.separateConnectedComponents"), TEXT("false"));
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.layering.strategy"), TEXT("NETWORK_SIMPLEX"));
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.cycleBreaking.strategy"), TEXT("MODEL_ORDER"));
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.crossingMinimization.strategy"), TEXT("LAYER_SWEEP"));
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.crossingMinimization.greedySwitch.type"), TEXT("TWO_SIDED"));
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.nodePlacement.strategy"), TEXT("BRANDES_KOEPF"));
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.nodePlacement.favorStraightEdges"), TEXT("true"));
	AddStringOption(
		Options, TEXT("org.eclipse.elk.layered.nodePlacement.bk.edgeStraightening"), TEXT("IMPROVE_STRAIGHTNESS")
	);
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.considerModelOrder.strategy"), TEXT("NODES_AND_EDGES"));
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.considerModelOrder.portModelOrder"), TEXT("true"));
	AddStringOption(Options, TEXT("org.eclipse.elk.layered.considerModelOrder.components"), TEXT("FORCE_MODEL_ORDER"));
	AddNumberOption(Options, TEXT("org.eclipse.elk.layered.considerModelOrder.crossingCounterNodeInfluence"), 0.001);
	AddNumberOption(Options, TEXT("org.eclipse.elk.layered.considerModelOrder.crossingCounterPortInfluence"), 0.001);
	AddNumberOption(Options, TEXT("org.eclipse.elk.layered.thoroughness"), 20.0);
}

void AddSpacingOptions(const TSharedRef<FJsonObject>& Options, const FElkSpacing& Spacing)
{
	AddNumberOption(Options, TEXT("org.eclipse.elk.spacing.nodeNode"), Spacing.NodeNode);
	AddNumberOption(Options, TEXT("org.eclipse.elk.layered.spacing.nodeNodeBetweenLayers"), Spacing.BetweenLayers);
	AddNumberOption(Options, TEXT("org.eclipse.elk.spacing.componentComponent"), Spacing.Components);
	AddNumberOption(Options, TEXT("org.eclipse.elk.spacing.edgeNode"), Spacing.EdgeNode);
	AddNumberOption(Options, TEXT("org.eclipse.elk.layered.spacing.edgeNodeBetweenLayers"), Spacing.EdgeNode);
	AddNumberOption(Options, TEXT("org.eclipse.elk.spacing.edgeEdge"), Spacing.EdgeEdge);
	AddNumberOption(Options, TEXT("org.eclipse.elk.layered.spacing.edgeEdgeBetweenLayers"), Spacing.EdgeEdge);
}

[[nodiscard]]
TSharedRef<FJsonObject> MakeRootOptions(const UFormatterSettings& Settings)
{
	const TSharedRef<FJsonObject> Options = MakeShared<FJsonObject>();
	AddLayeredStrategyOptions(Options);
	AddSpacingOptions(Options, ElkSpacingFor(Settings));
	AddStringOption(Options, TEXT("org.eclipse.elk.padding"), TEXT("[top=0,left=0,bottom=0,right=0]"));
	return Options;
}

[[nodiscard]]
TSharedRef<FJsonObject> MakeNodeOptions(const UEdGraphNode& Node)
{
	const TCHAR* LayerConstraintKey = TEXT("org.eclipse.elk.layered.layering.layerConstraint");
	const TSharedRef<FJsonObject> Options = MakeShared<FJsonObject>();
	AddStringOption(Options, TEXT("org.eclipse.elk.portConstraints"), TEXT("FIXED_POS"));
	const bool bHasIncomingExecution = HasLinkedExecutionPin(Node, EGPD_Input);
	const bool bHasOutgoingExecution = HasLinkedExecutionPin(Node, EGPD_Output);
	if (!bHasIncomingExecution && bHasOutgoingExecution)
	{
		AddStringOption(Options, LayerConstraintKey, TEXT("FIRST"));
	}
	else if (bHasIncomingExecution && !bHasOutgoingExecution)
	{
		AddStringOption(Options, LayerConstraintKey, TEXT("LAST"));
	}
	return Options;
}

[[nodiscard]]
TSharedRef<FJsonObject> MakePortOptions(const UEdGraphPin& Pin)
{
	const TSharedRef<FJsonObject> Options = MakeShared<FJsonObject>();
	AddStringOption(Options, TEXT("org.eclipse.elk.port.side"), Pin.Direction == EGPD_Input ? TEXT("WEST") : TEXT("EAST"));
	AddNumberOption(Options, TEXT("org.eclipse.elk.port.index"), DirectionOrdinal(Pin));
	return Options;
}

[[nodiscard]]
TSharedRef<FJsonObject> MakePortJson(
	const UEdGraphPin& Pin, const FElkNodeBinding& Binding, const FString& PortId, const double OffsetY
)
{
	const double HalfPort = PortExtent * 0.5;
	const TSharedRef<FJsonObject> PortJson = MakeShared<FJsonObject>();
	PortJson->SetStringField(TEXT("id"), PortId);
	PortJson->SetNumberField(TEXT("x"), Pin.Direction == EGPD_Input ? -HalfPort : Binding.Size.X - HalfPort);
	PortJson->SetNumberField(TEXT("y"), FMath::Clamp(OffsetY - HalfPort, -HalfPort, Binding.Size.Y - HalfPort));
	PortJson->SetNumberField(TEXT("width"), PortExtent);
	PortJson->SetNumberField(TEXT("height"), PortExtent);
	PortJson->SetObjectField(TEXT("layoutOptions"), MakePortOptions(Pin));
	return PortJson;
}

[[nodiscard]]
TSharedRef<FJsonObject> MakeEdgeJson(const FElkEdgeBinding& Binding, const FString& SourcePort, const FString& TargetPort)
{
	const double Priority = Binding.bExecution ? ExecutionEdgePriority : DataEdgePriority;
	const TSharedRef<FJsonObject> Options = MakeShared<FJsonObject>();
	AddNumberOption(Options, TEXT("org.eclipse.elk.layered.priority.direction"), Priority);
	AddNumberOption(Options, TEXT("org.eclipse.elk.layered.priority.straightness"), Priority);
	const TSharedRef<FJsonObject> EdgeJson = MakeShared<FJsonObject>();
	EdgeJson->SetStringField(TEXT("id"), Binding.Id);
	EdgeJson->SetArrayField(TEXT("sources"), { MakeShared<FJsonValueString>(SourcePort) });
	EdgeJson->SetArrayField(TEXT("targets"), { MakeShared<FJsonValueString>(TargetPort) });
	EdgeJson->SetObjectField(TEXT("layoutOptions"), Options);
	return EdgeJson;
}

[[nodiscard]]
bool IsBeforeInModelOrder(const UEdGraphNode& Left, const UEdGraphNode& Right)
{
	if (Left.NodePosY != Right.NodePosY) { return Left.NodePosY < Right.NodePosY; }
	if (Left.NodePosX != Right.NodePosX) { return Left.NodePosX < Right.NodePosX; }
	return NodeStableKey(Left) < NodeStableKey(Right);
}

[[nodiscard]]
TArray<UEdGraphNode*> CollectNodesInModelOrder(UEdGraph& Graph)
{
	TArray<UEdGraphNode*> Nodes;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>()) { Nodes.Add(Node); }
	}
	Nodes.Sort([](const UEdGraphNode& Left, const UEdGraphNode& Right) { return IsBeforeInModelOrder(Left, Right); });
	return Nodes;
}

class FElkProblemBuilder
{
public:
	explicit FElkProblemBuilder(const K2::FGraphGeometrySnapshot& InGeometry)
		: Geometry(InGeometry)
	{
	}

	[[nodiscard]]
	FElkProblem Build(UEdGraph& Graph, const UFormatterSettings& Settings)
	{
		for (UEdGraphNode* Node : CollectNodesInModelOrder(Graph))
		{
			AddNode(*Node);
		}
		for (const FElkNodeBinding& Binding : Problem.Nodes)
		{
			AddNodeEdges(Binding);
		}
		Problem.Json->SetStringField(TEXT("id"), TEXT("root"));
		Problem.Json->SetObjectField(TEXT("layoutOptions"), MakeRootOptions(Settings));
		Problem.Json->SetArrayField(TEXT("children"), Children);
		Problem.Json->SetArrayField(TEXT("edges"), EdgeValues);
		return MoveTemp(Problem);
	}

private:
	void AddNode(UEdGraphNode& Node)
	{
		FElkNodeBinding& Binding = Problem.Nodes.AddDefaulted_GetRef();
		Binding.Id = FString::Printf(TEXT("n%d"), Problem.Nodes.Num() - 1);
		Binding.Node = &Node;
		Binding.Size = ResolveNodeSize(Node, Geometry);
		NodeIds.Add(&Node, Binding.Id);
		Children.Add(MakeShared<FJsonValueObject>(MakeNodeJson(Binding)));
	}

	[[nodiscard]]
	TSharedRef<FJsonObject> MakeNodeJson(const FElkNodeBinding& Binding)
	{
		const TSharedRef<FJsonObject> NodeJson = MakeShared<FJsonObject>();
		NodeJson->SetStringField(TEXT("id"), Binding.Id);
		NodeJson->SetNumberField(TEXT("x"), Binding.Node->NodePosX);
		NodeJson->SetNumberField(TEXT("y"), Binding.Node->NodePosY);
		NodeJson->SetNumberField(TEXT("width"), Binding.Size.X);
		NodeJson->SetNumberField(TEXT("height"), Binding.Size.Y);
		NodeJson->SetObjectField(TEXT("layoutOptions"), MakeNodeOptions(*Binding.Node));
		NodeJson->SetArrayField(TEXT("ports"), MakePorts(Binding));
		return NodeJson;
	}

	[[nodiscard]]
	TArray<TSharedPtr<FJsonValue>> MakePorts(const FElkNodeBinding& Binding)
	{
		TArray<TSharedPtr<FJsonValue>> Ports;
		for (const UEdGraphPin* Pin : Binding.Node->Pins)
		{
			if (Pin == nullptr || Pin->LinkedTo.IsEmpty()) { continue; }
			const FElkPinOffset Offset = ResolvePinOffset(*Pin, Binding.Size, Geometry);
			const FString PortId = FString::Printf(TEXT("%s_p%d"), *Binding.Id, Ports.Num());
			PortIds.Add(Pin, PortId);
			Ports.Add(MakeShared<FJsonValueObject>(MakePortJson(*Pin, Binding, PortId, Offset.Offset.Y)));
			++Problem.SubmittedPorts;
			Problem.MeasuredPorts += Offset.Source == EPinOffsetSource::Measured ? 1 : 0;
		}
		return Ports;
	}

	[[nodiscard]]
	bool IsSubmittedEdge(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin) const
	{
		return InputPin.Direction == EGPD_Input && NodeIds.Contains(InputPin.GetOwningNodeUnchecked())
			&& PortIds.Contains(&OutputPin) && PortIds.Contains(&InputPin);
	}

	void AddNodeEdges(const FElkNodeBinding& Binding)
	{
		for (UEdGraphPin* OutputPin : Binding.Node->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			for (UEdGraphPin* InputPin : OutputPin->LinkedTo)
			{
				if (InputPin != nullptr && IsSubmittedEdge(*OutputPin, *InputPin)) { AddEdge(*OutputPin, *InputPin); }
			}
		}
	}

	void AddEdge(UEdGraphPin& OutputPin, UEdGraphPin& InputPin)
	{
		FElkEdgeBinding& Binding = Problem.Edges.AddDefaulted_GetRef();
		Binding.Id = FString::Printf(TEXT("e%d"), Problem.Edges.Num() - 1);
		Binding.OutputPin = &OutputPin;
		Binding.InputPin = &InputPin;
		Binding.bExecution = IsExecutionPin(OutputPin) && IsExecutionPin(InputPin);
		const TSharedRef<FJsonObject> EdgeJson =
			MakeEdgeJson(Binding, PortIds.FindChecked(&OutputPin), PortIds.FindChecked(&InputPin));
		EdgeValues.Add(MakeShared<FJsonValueObject>(EdgeJson));
	}

	const K2::FGraphGeometrySnapshot& Geometry;
	FElkProblem Problem;
	TMap<const UEdGraphNode*, FString> NodeIds;
	TMap<const UEdGraphPin*, FString> PortIds;
	TArray<TSharedPtr<FJsonValue>> Children;
	TArray<TSharedPtr<FJsonValue>> EdgeValues;
};

[[nodiscard]]
TValueOrError<FString, FString> SerializeProblem(const FElkProblem& Problem)
{
	FString Payload;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Payload);
	if (!FJsonSerializer::Serialize(Problem.Json, Writer))
	{
		return MakeError(TEXT("Could not serialize the ELK input graph."));
	}
	return MakeValue(MoveTemp(Payload));
}

[[nodiscard]]
FElkFiles MakeFiles(const FString& ArtifactDirectory)
{
	FElkFiles Files;
	Files.Lifetime = ArtifactDirectory.IsEmpty() ? EElkFileLifetime::DeleteAfterRun : EElkFileLifetime::Keep;
	const bool bKeepFiles = Files.Lifetime == EElkFileLifetime::Keep;
	const FString RequestedDirectory =
		bKeepFiles ? ArtifactDirectory
				   : FPaths::Combine(FPaths::ProjectIntermediateDir(), TEXT("GraphFormatter"), TEXT("Elk"));
	Files.Directory = FPaths::ConvertRelativePathToFull(RequestedDirectory);
	FPaths::NormalizeDirectoryName(Files.Directory);
	IFileManager::Get().MakeDirectory(*Files.Directory, true);
	const FString Stem = bKeepFiles ? TEXT("elk") : TEXT("elk-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	Files.Input = FPaths::Combine(Files.Directory, Stem + TEXT("_input.json"));
	Files.Output = FPaths::Combine(Files.Directory, Stem + TEXT("_output.json"));
	Files.ProcessLog = FPaths::Combine(Files.Directory, Stem + TEXT("_process.txt"));
	return Files;
}

void CleanupDisposableFiles(const FElkFiles& Files)
{
	if (Files.Lifetime == EElkFileLifetime::Keep) { return; }
	IFileManager::Get().Delete(*Files.Input, false, true);
	IFileManager::Get().Delete(*Files.Output, false, true);
	IFileManager::Get().Delete(*Files.ProcessLog, false, true);
}

[[nodiscard]]
TValueOrError<void, FString> SaveInput(const FString& Payload, const FElkFiles& Files)
{
	if (!FFileHelper::SaveStringToFile(Payload, *Files.Input, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		return MakeError(FString::Printf(TEXT("Could not write ELK input '%s'."), *Files.Input));
	}
	return MakeValue();
}

[[nodiscard]]
TValueOrError<FElkResources, FString> FindElkResources()
{
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("GraphFormatter"));
	if (!Plugin.IsValid()) { return MakeError(TEXT("The GraphFormatter plugin directory could not be resolved.")); }
	FElkResources Resources;
	Resources.WorkingDirectory =
		FPaths::ConvertRelativePathToFull(FPaths::Combine(Plugin->GetBaseDir(), TEXT("Resources"), TEXT("ElkJs")));
	FPaths::NormalizeDirectoryName(Resources.WorkingDirectory);
	Resources.Script = FPaths::Combine(Resources.WorkingDirectory, TEXT("run-layout.cjs"));
	const FString Bundle =
		FPaths::Combine(Resources.WorkingDirectory, TEXT("package"), TEXT("lib"), TEXT("elk.bundled.js"));
	if (!FPaths::FileExists(Resources.Script) || !FPaths::FileExists(Bundle))
	{
		return MakeError(
			FString::Printf(TEXT("elkjs %s resources are incomplete beneath '%s'."), ElkJsVersion, *Resources.WorkingDirectory)
		);
	}
	return MakeValue(MoveTemp(Resources));
}

[[nodiscard]]
FString ResolveNodeExecutable()
{
	FString Executable = FPlatformMisc::GetEnvironmentVariable(TEXT("GRAPHFORMATTER_ELK_NODE"));
	Executable.TrimStartAndEndInline();
	return Executable.IsEmpty() ? TEXT("node") : Executable;
}

enum class EBoundedPipeState : uint8
{
	Open,
	Unavailable,
};

class FBoundedChildPipe final
{
public:
	FBoundedChildPipe()
	{
		if (!FPlatformProcess::CreatePipe(Read, Write)) { Close(); }
	}

	~FBoundedChildPipe() { Close(); }

	FBoundedChildPipe(const FBoundedChildPipe&) = delete;
	FBoundedChildPipe& operator=(const FBoundedChildPipe&) = delete;

	[[nodiscard]]
	EBoundedPipeState GetState() const noexcept
	{ return Read != nullptr && Write != nullptr ? EBoundedPipeState::Open : EBoundedPipeState::Unavailable; }

	[[nodiscard]]
	void* GetChildEnd() const noexcept
	{ return Write; }

	void Drain()
	{
		TArray<uint8> Chunk;
		if (FPlatformProcess::ReadPipeToArray(Read, Chunk)) { Bytes.Append(Chunk); }
	}

	[[nodiscard]]
	FString ToText() const
	{ return FString::ConstructFromPtrSize(reinterpret_cast<const UTF8CHAR*>(Bytes.GetData()), Bytes.Num()); }

private:
	void Close()
	{
		FPlatformProcess::ClosePipe(Read, Write);
		Read = nullptr;
		Write = nullptr;
	}

	void* Read = nullptr;
	void* Write = nullptr;
	TArray<uint8> Bytes;
};

[[nodiscard]]
FProcHandle LaunchBoundedProcess(
	const FBoundedProcessRequest& Request, const FBoundedChildPipe& StdOut, const FBoundedChildPipe& StdErr, uint32& OutProcessId
)
{
	constexpr bool bLaunchDetached = false;
	constexpr bool bLaunchHidden = true;
	constexpr bool bLaunchReallyHidden = true;
	constexpr int32 NormalPriority = 0;
	const TCHAR* WorkingDirectory = Request.WorkingDirectory.IsEmpty() ? nullptr : *Request.WorkingDirectory;
	return FPlatformProcess::CreateProc(
		*Request.Executable,
		*Request.Arguments,
		bLaunchDetached,
		bLaunchHidden,
		bLaunchReallyHidden,
		&OutProcessId,
		NormalPriority,
		WorkingDirectory,
		StdOut.GetChildEnd(),
		nullptr,
		StdErr.GetChildEnd()
	);
}

[[nodiscard]]
EBoundedProcessStatus WaitForBoundedProcess(
	FProcHandle& Process, const double TimeoutSeconds, FBoundedChildPipe& StdOut, FBoundedChildPipe& StdErr
)
{
	const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	while (FPlatformProcess::IsProcRunning(Process))
	{
		// WHY: a child blocks once a full pipe is not read, so both pipes are drained while waiting.
		StdOut.Drain();
		StdErr.Drain();
		if (FPlatformTime::Seconds() >= Deadline) { return EBoundedProcessStatus::TimedOut; }
		FPlatformProcess::Sleep(BoundedProcessPollSeconds);
	}
	StdOut.Drain();
	StdErr.Drain();
	return EBoundedProcessStatus::Exited;
}

void FinishBoundedProcess(FProcHandle& Process, FBoundedProcessResult& Result)
{
	constexpr bool bKillTree = true;
	if (Result.Status == EBoundedProcessStatus::TimedOut) { FPlatformProcess::TerminateProc(Process, bKillTree); }
	else if (!FPlatformProcess::GetProcReturnCode(Process, &Result.ReturnCode)) { Result.ReturnCode = INDEX_NONE; }
	FPlatformProcess::CloseProc(Process);
}

[[nodiscard]]
FString DescribeExitFailure(const int32 ReturnCode, const FString& StdErr)
{
	return FString::Printf(
		TEXT("elkjs %s exited with code %d%s%s."),
		ElkJsVersion,
		ReturnCode,
		StdErr.IsEmpty() ? TEXT("") : TEXT(": "),
		*StdErr.TrimStartAndEnd()
	);
}

[[nodiscard]]
double ElkTimeoutSeconds()
{
	const float Configured = CVarElkTimeoutSeconds.GetValueOnAnyThread();
	return Configured > 0.0f ? static_cast<double>(Configured) : DefaultElkTimeoutSeconds;
}

void SaveProcessLog(const FString& NodeExecutable, const FBoundedProcessResult& Process, const FString& Filename)
{
	const FString ProcessLog = FString::Printf(
		TEXT("executable=%s\nstatus=%s\nreturn_code=%d\n\n[stdout]\n%s\n\n[stderr]\n%s\n"),
		*NodeExecutable,
		DescribeBoundedProcessStatus(Process.Status),
		Process.ReturnCode,
		*Process.StdOut,
		*Process.StdErr
	);
	FFileHelper::SaveStringToFile(ProcessLog, *Filename, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}

[[nodiscard]]
FString DescribeLaunchFailure(const FString& NodeExecutable)
{
	return FString::Printf(
		TEXT("Could not launch '%s'. Install Node.js or set GRAPHFORMATTER_ELK_NODE to its executable path."), *NodeExecutable
	);
}

[[nodiscard]]
FString DescribeTimeout(const double TimeoutSeconds)
{
	return FString::Printf(
		TEXT("elkjs %s did not finish within %.0f s and was stopped. Raise GraphFormatter.ElkTimeoutSeconds to allow more time."),
		ElkJsVersion,
		TimeoutSeconds
	);
}

[[nodiscard]]
TValueOrError<void, FString> RunProcess(const FString& NodeExecutable, const FElkResources& Resources, const FElkFiles& Files)
{
	FBoundedProcessRequest Request;
	Request.Executable = NodeExecutable;
	Request.Arguments = FString::Printf(TEXT("\"%s\" \"%s\" \"%s\""), *Resources.Script, *Files.Input, *Files.Output);
	Request.WorkingDirectory = Resources.WorkingDirectory;
	Request.TimeoutSeconds = ElkTimeoutSeconds();
	const FBoundedProcessResult Process = RunBoundedProcess(Request);
	SaveProcessLog(NodeExecutable, Process, Files.ProcessLog);
	if (Process.Status == EBoundedProcessStatus::LaunchFailed)
	{
		return MakeError(DescribeLaunchFailure(NodeExecutable));
	}
	if (Process.Status == EBoundedProcessStatus::TimedOut)
	{
		return MakeError(DescribeTimeout(Request.TimeoutSeconds));
	}
	if (Process.ReturnCode != 0 || !FPaths::FileExists(Files.Output))
	{
		return MakeError(DescribeExitFailure(Process.ReturnCode, Process.StdErr));
	}
	return MakeValue();
}

[[nodiscard]]
TValueOrError<TSharedRef<FJsonObject>, FString> LoadJson(const FString& Filename)
{
	FString Payload;
	if (!FFileHelper::LoadFileToString(Payload, *Filename))
	{
		return MakeError(FString::Printf(TEXT("Could not read ELK output '%s'."), *Filename));
	}
	TSharedPtr<FJsonObject> Json;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Payload);
	if (!FJsonSerializer::Deserialize(Reader, Json) || !Json.IsValid())
	{
		return MakeError(FString::Printf(TEXT("Could not parse ELK output '%s'."), *Filename));
	}
	return MakeValue(Json.ToSharedRef());
}

[[nodiscard]]
TValueOrError<TSharedRef<FJsonObject>, FString> RunElkOnInput(
	const FString& InputPayload, const FElkFiles& Files, const FString& NodeExecutable
)
{
	TValueOrError<void, FString> Saved = SaveInput(InputPayload, Files);
	if (Saved.HasError()) { return MakeError(Saved.StealError()); }
	TValueOrError<FElkResources, FString> Resources = FindElkResources();
	if (Resources.HasError()) { return MakeError(Resources.StealError()); }
	TValueOrError<void, FString> Ran = RunProcess(NodeExecutable, Resources.GetValue(), Files);
	if (Ran.HasError()) { return MakeError(Ran.StealError()); }
	return LoadJson(Files.Output);
}

[[nodiscard]]
TOptional<TPair<FString, FVector2D>> ReadChildPosition(const TSharedPtr<FJsonValue>& ChildValue)
{
	const TSharedPtr<FJsonObject> Child = ChildValue.IsValid() ? ChildValue->AsObject() : nullptr;
	FString Id;
	double X = 0.0;
	double Y = 0.0;
	if (!Child.IsValid() || !Child->TryGetStringField(TEXT("id"), Id) || !Child->TryGetNumberField(TEXT("x"), X)
		|| !Child->TryGetNumberField(TEXT("y"), Y))
	{
		return {};
	}
	return TPair<FString, FVector2D>(MoveTemp(Id), FVector2D(X, Y));
}

[[nodiscard]]
TValueOrError<FElkOutputPositions, FString> ReadOutputPositions(const FJsonObject& Output)
{
	const TArray<TSharedPtr<FJsonValue>>* Children = nullptr;
	if (!Output.TryGetArrayField(TEXT("children"), Children) || Children == nullptr)
	{
		return MakeError(TEXT("ELK output contains no child-node array."));
	}
	FElkOutputPositions Positions;
	for (const TSharedPtr<FJsonValue>& ChildValue : *Children)
	{
		const TOptional<TPair<FString, FVector2D>> Child = ReadChildPosition(ChildValue);
		if (!Child.IsSet()) { continue; }
		Positions.ById.Add(Child->Key, Child->Value);
		Positions.Minimum.X = FMath::Min(Positions.Minimum.X, Child->Value.X);
		Positions.Minimum.Y = FMath::Min(Positions.Minimum.Y, Child->Value.Y);
	}
	return MakeValue(MoveTemp(Positions));
}

[[nodiscard]]
FVector2D MinimumNodePosition(const TArray<FElkNodeBinding>& Bindings)
{
	FVector2D Minimum(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
	for (const FElkNodeBinding& Binding : Bindings)
	{
		Minimum.X = FMath::Min(Minimum.X, static_cast<double>(Binding.Node->NodePosX));
		Minimum.Y = FMath::Min(Minimum.Y, static_cast<double>(Binding.Node->NodePosY));
	}
	return Minimum;
}

[[nodiscard]]
int32 MoveNodesToElkPositions(
	TArray<FElkNodeBinding>& Bindings, const FElkOutputPositions& Positions, const FVector2D Translation, const double GridSize
)
{
	int32 Positioned = 0;
	for (FElkNodeBinding& Binding : Bindings)
	{
		const FVector2D* Position = Positions.ById.Find(Binding.Id);
		if (Position == nullptr) { continue; }
		Binding.ElkPosition = *Position + Translation;
		Binding.Node->NodePosX = FMath::RoundToInt32(Snap(Binding.ElkPosition.X, GridSize));
		Binding.Node->NodePosY = FMath::RoundToInt32(Snap(Binding.ElkPosition.Y, GridSize));
		++Positioned;
	}
	return Positioned;
}

[[nodiscard]]
TValueOrError<FElkNodePlacement, FString> ApplyNodePositions(
	const FJsonObject& Output, TArray<FElkNodeBinding>& Bindings, const double GridSize
)
{
	TValueOrError<FElkOutputPositions, FString> Read = ReadOutputPositions(Output);
	if (Read.HasError()) { return MakeError(Read.StealError()); }
	const FElkOutputPositions& Positions = Read.GetValue();
	if (Positions.ById.Num() != Bindings.Num())
	{
		return MakeError(
			FString::Printf(TEXT("ELK returned positions for %d/%d submitted nodes."), Positions.ById.Num(), Bindings.Num())
		);
	}
	const FVector2D MinimumOriginal = MinimumNodePosition(Bindings);
	const FVector2D SnappedAnchor(Snap(MinimumOriginal.X, GridSize), Snap(MinimumOriginal.Y, GridSize));
	FElkNodePlacement Placement;
	Placement.Translation = SnappedAnchor - Positions.Minimum;
	Placement.PositionedNodes = MoveNodesToElkPositions(Bindings, Positions, Placement.Translation, GridSize);
	if (Placement.PositionedNodes != Bindings.Num())
	{
		return MakeError(
			FString::Printf(TEXT("ELK positions matched %d/%d submitted node ids."), Placement.PositionedNodes, Bindings.Num())
		);
	}
	return MakeValue(Placement);
}

[[nodiscard]]
bool IsHorizontal(const FVector2D First, const FVector2D Second) noexcept
{ return FMath::IsNearlyEqual(First.Y, Second.Y, PointTolerance); }

[[nodiscard]]
bool IsVertical(const FVector2D First, const FVector2D Second) noexcept
{ return FMath::IsNearlyEqual(First.X, Second.X, PointTolerance); }

[[nodiscard]]
bool IsStraightThrough(const FVector2D First, const FVector2D Middle, const FVector2D Last) noexcept
{
	const bool bHorizontalRun = IsHorizontal(First, Middle) && IsHorizontal(Middle, Last);
	const bool bVerticalRun = IsVertical(First, Middle) && IsVertical(Middle, Last);
	return bHorizontalRun || bVerticalRun;
}

[[nodiscard]]
TArray<FVector2D> SimplifyOrthogonalPolyline(const TArray<FVector2D>& Points)
{
	TArray<FVector2D> Result;
	for (const FVector2D Point : Points)
	{
		if (!Result.IsEmpty() && Result.Last().Equals(Point, PointTolerance)) { continue; }
		Result.Add(Point);
		while (Result.Num() >= 3 && IsStraightThrough(Result[Result.Num() - 3], Result[Result.Num() - 2], Result.Last()))
		{
			Result.RemoveAt(Result.Num() - 2);
		}
	}
	return Result;
}

[[nodiscard]]
TArray<FVector2D> MakeElbowRoute(const FVector2D OutputAnchor, const FVector2D InputAnchor, const double GridSize)
{
	const double ExactMiddleX = (OutputAnchor.X + InputAnchor.X) * 0.5;
	const double SnappedMiddleX = Snap(ExactMiddleX, GridSize);
	const bool bSnapReachesAnEnd = FMath::IsNearlyEqual(SnappedMiddleX, OutputAnchor.X, PointTolerance)
								|| FMath::IsNearlyEqual(SnappedMiddleX, InputAnchor.X, PointTolerance);
	const double MiddleX = bSnapReachesAnEnd ? ExactMiddleX : SnappedMiddleX;
	return SimplifyOrthogonalPolyline(
		{ OutputAnchor, FVector2D(MiddleX, OutputAnchor.Y), FVector2D(MiddleX, InputAnchor.Y), InputAnchor }
	);
}

void AttachRouteEnds(TArray<FVector2D>& Points, const FVector2D OutputAnchor, const FVector2D InputAnchor)
{
	const int32 BeforeEnd = Points.Num() - 2;
	const FVector2D OriginalStart = Points[0];
	const FVector2D OriginalSecond = Points[1];
	const FVector2D OriginalBeforeEnd = Points[BeforeEnd];
	const FVector2D OriginalEnd = Points.Last();
	Points[0] = OutputAnchor;
	Points.Last() = InputAnchor;
	if (IsHorizontal(OriginalStart, OriginalSecond)) { Points[1].Y = OutputAnchor.Y; }
	else if (IsVertical(OriginalStart, OriginalSecond)) { Points[1].X = OutputAnchor.X; }
	if (IsHorizontal(OriginalBeforeEnd, OriginalEnd)) { Points[BeforeEnd].Y = InputAnchor.Y; }
	else if (IsVertical(OriginalBeforeEnd, OriginalEnd)) { Points[BeforeEnd].X = InputAnchor.X; }
}

[[nodiscard]]
TArray<FVector2D> RetargetRoute(
	TArray<FVector2D> Points, const FVector2D OutputAnchor, const FVector2D InputAnchor, const double GridSize
)
{
	if (Points.Num() < 2) { return {}; }
	const bool bIsSingleSegment = Points.Num() == 2;
	if (bIsSingleSegment && !FMath::IsNearlyEqual(OutputAnchor.Y, InputAnchor.Y, PointTolerance))
	{
		return MakeElbowRoute(OutputAnchor, InputAnchor, GridSize);
	}
	AttachRouteEnds(Points, OutputAnchor, InputAnchor);
	return SimplifyOrthogonalPolyline(Points);
}

[[nodiscard]]
TOptional<FVector2D> ReadPoint(const TSharedPtr<FJsonObject>& Json)
{
	double X = 0.0;
	double Y = 0.0;
	if (!Json.IsValid() || !Json->TryGetNumberField(TEXT("x"), X) || !Json->TryGetNumberField(TEXT("y"), Y))
	{
		return {};
	}
	return FVector2D(X, Y);
}

[[nodiscard]]
TOptional<FVector2D> ReadPointField(const FJsonObject& Section, const TCHAR* Field)
{
	const TSharedPtr<FJsonObject>* Point = nullptr;
	if (!Section.TryGetObjectField(Field, Point) || Point == nullptr) { return {}; }
	return ReadPoint(*Point);
}

void AppendBendPoints(const FJsonObject& Section, const FVector2D Translation, TArray<FVector2D>& Points)
{
	const TArray<TSharedPtr<FJsonValue>>* BendPoints = nullptr;
	if (!Section.TryGetArrayField(TEXT("bendPoints"), BendPoints) || BendPoints == nullptr) { return; }
	for (const TSharedPtr<FJsonValue>& BendValue : *BendPoints)
	{
		const TOptional<FVector2D> Bend = ReadPoint(BendValue.IsValid() ? BendValue->AsObject() : nullptr);
		if (Bend.IsSet()) { Points.Add(*Bend + Translation); }
	}
}

[[nodiscard]]
TArray<FVector2D> ReadSectionPoints(const TSharedPtr<FJsonObject>& Section, const FVector2D Translation)
{
	if (!Section.IsValid()) { return {}; }
	const TOptional<FVector2D> Start = ReadPointField(*Section, TEXT("startPoint"));
	const TOptional<FVector2D> End = ReadPointField(*Section, TEXT("endPoint"));
	if (!Start.IsSet() || !End.IsSet()) { return {}; }
	TArray<FVector2D> Points{ *Start + Translation };
	AppendBendPoints(*Section, Translation, Points);
	Points.Add(*End + Translation);
	return Points;
}

[[nodiscard]]
TArray<FVector2D> ReadOnlySectionPoints(const FJsonObject& EdgeJson, const FVector2D Translation)
{
	const TArray<TSharedPtr<FJsonValue>>* Sections = nullptr;
	if (!EdgeJson.TryGetArrayField(TEXT("sections"), Sections) || Sections == nullptr || Sections->Num() != 1)
	{
		return {};
	}
	const TSharedPtr<FJsonValue>& Section = (*Sections)[0];
	return ReadSectionPoints(Section.IsValid() ? Section->AsObject() : nullptr, Translation);
}

[[nodiscard]]
K2::FPlannedReroute MakePlannedReroute(
	const FElkEdgeBinding& Binding, const FVector2D OutputAnchor, const FVector2D InputAnchor, const TArray<FVector2D>& Points
)
{
	K2::FPlannedReroute Route;
	Route.Edge.OutputPin = Binding.OutputPin;
	Route.Edge.InputPin = Binding.InputPin;
	Route.Edge.OutputAnchor = OutputAnchor;
	Route.Edge.InputAnchor = InputAnchor;
	Route.Edge.StableKey = TEXT("elk:") + Binding.Id;
	Route.Edge.bExecution = Binding.bExecution;
	Route.Waypoints.Append(&Points[1], Points.Num() - 2);
	Route.OutputNode = Binding.OutputPin->GetOwningNodeUnchecked();
	Route.InputNode = Binding.InputPin->GetOwningNodeUnchecked();
	Route.OutputPinId = Binding.OutputPin->PinId;
	Route.InputPinId = Binding.InputPin->PinId;
	return Route;
}

class FElkRoutePlanner
{
public:
	FElkRoutePlanner(
		const TArray<FElkEdgeBinding>& Bindings,
		const K2::FGraphGeometrySnapshot& InGeometry,
		const UFormatterSettings& InSettings,
		const FVector2D InTranslation
	)
		: Geometry(InGeometry)
		, Settings(InSettings)
		, Translation(InTranslation)
	{
		for (const FElkEdgeBinding& Binding : Bindings)
		{
			BindingById.Add(Binding.Id, &Binding);
		}
	}

	[[nodiscard]]
	TOptional<FElkRoutePlan> Plan(const FJsonObject& Output) const
	{
		const TArray<TSharedPtr<FJsonValue>>* Edges = nullptr;
		if (!Output.TryGetArrayField(TEXT("edges"), Edges) || Edges == nullptr) { return {}; }
		FElkRoutePlan Result;
		for (const TSharedPtr<FJsonValue>& EdgeValue : *Edges)
		{
			const TSharedPtr<FJsonObject> EdgeJson = EdgeValue.IsValid() ? EdgeValue->AsObject() : nullptr;
			if (EdgeJson.IsValid()) { PlanEdge(*EdgeJson, Result); }
		}
		return Result;
	}

private:
	[[nodiscard]]
	const FElkEdgeBinding* FindBinding(const FJsonObject& EdgeJson) const
	{
		FString Id;
		if (!EdgeJson.TryGetStringField(TEXT("id"), Id)) { return nullptr; }
		const FElkEdgeBinding* const* Binding = BindingById.Find(Id);
		return Binding != nullptr ? *Binding : nullptr;
	}

	void PlanEdge(const FJsonObject& EdgeJson, FElkRoutePlan& Result) const
	{
		const FElkEdgeBinding* Binding = FindBinding(EdgeJson);
		if (Binding == nullptr) { return; }
		TArray<FVector2D> Points = ReadOnlySectionPoints(EdgeJson, Translation);
		if (Points.Num() < 2) { return; }
		++Result.EdgesWithRoutes;
		const FVector2D OutputAnchor = ResolvePinAnchor(*Binding->OutputPin, Geometry);
		const FVector2D InputAnchor = ResolvePinAnchor(*Binding->InputPin, Geometry);
		Points = RetargetRoute(MoveTemp(Points), OutputAnchor, InputAnchor, Settings.K2LayoutCellSize);
		if (Points.Num() <= 2) { return; }
		if (Points.Num() - 2 > Settings.K2MaxGeneratedKnots)
		{
			++Result.KnotLimitRejections;
			return;
		}
		Result.Plan.Routes.Add(MakePlannedReroute(*Binding, OutputAnchor, InputAnchor, Points));
	}

	TMap<FString, const FElkEdgeBinding*> BindingById;
	const K2::FGraphGeometrySnapshot& Geometry;
	const UFormatterSettings& Settings;
	FVector2D Translation;
};

class FElkLayoutRun
{
public:
	FElkLayoutRun(UEdGraph& InGraph, const K2::FGraphGeometrySnapshot& InGeometry, const UFormatterSettings& InSettings)
		: Graph(InGraph)
		, Geometry(InGeometry)
		, Settings(InSettings)
		, Problem(FElkProblemBuilder(InGeometry).Build(InGraph, InSettings))
	{
		Result.SubmittedPorts = Problem.SubmittedPorts;
		Result.MeasuredPorts = Problem.MeasuredPorts;
		Result.SubmittedEdges = Problem.Edges.Num();
	}

	[[nodiscard]]
	FElkLayoutResult Run(const FString& ArtifactDirectory)
	{
		TValueOrError<void, FString> LaidOut = LayOut(ArtifactDirectory);
		if (LaidOut.HasError()) { Result.Diagnostics.Add(LaidOut.StealError()); }
		return MoveTemp(Result);
	}

private:
	[[nodiscard]]
	TValueOrError<void, FString> LayOut(const FString& ArtifactDirectory)
	{
		if (Problem.Nodes.Num() < MinimumElkNodes)
		{
			return MakeError(TEXT("ELK needs at least two non-comment graph nodes."));
		}
		TValueOrError<FString, FString> Payload = SerializeProblem(Problem);
		if (Payload.HasError()) { return MakeError(Payload.StealError()); }
		const FElkFiles Files = MakeFiles(ArtifactDirectory);
		ON_SCOPE_EXIT { CleanupDisposableFiles(Files); };
		Result.NodeExecutable = ResolveNodeExecutable();
		TValueOrError<TSharedRef<FJsonObject>, FString> Output =
			RunElkOnInput(Payload.GetValue(), Files, Result.NodeExecutable);
		if (Output.HasError()) { return MakeError(Output.StealError()); }
		return ApplyOutput(*Output.GetValue());
	}

	[[nodiscard]]
	TValueOrError<void, FString> ApplyOutput(const FJsonObject& Output)
	{
		TValueOrError<FElkNodePlacement, FString> Placement =
			ApplyNodePositions(Output, Problem.Nodes, ElkGridSize(Settings));
		if (Placement.HasError()) { return MakeError(Placement.StealError()); }
		Result.PositionedNodes = Placement.GetValue().PositionedNodes;
		ApplyRoutes(Output, Placement.GetValue().Translation);
		AddSummary();
		return MakeValue();
	}

	void ApplyRoutes(const FJsonObject& Output, const FVector2D Translation)
	{
		const TOptional<FElkRoutePlan> RoutePlan =
			FElkRoutePlanner(Problem.Edges, Geometry, Settings, Translation).Plan(Output);
		const K2::FRerouteResult Routes = RoutePlan.IsSet() ? K2::FK2RerouteRouter::ApplyPlan(Graph, RoutePlan->Plan)
															: K2::FRerouteResult{};
		Result.EdgesWithRoutes = RoutePlan.IsSet() ? RoutePlan->EdgesWithRoutes : 0;
		Result.KnotLimitRejections = RoutePlan.IsSet() ? RoutePlan->KnotLimitRejections : 0;
		Result.MaterializedRoutes = Routes.RoutedWires;
		Result.CreatedKnots = Routes.CreatedKnots;
		Result.Diagnostics.Append(Routes.Diagnostics);
		Result.bSucceeded = Result.PositionedNodes == Problem.Nodes.Num() && !Routes.HasFatalError();
	}

	void AddSummary()
	{
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("elkjs %s positioned %d nodes with %d/%d measured linked ports; returned %d/%d edge routes and materialized %d routes (%d knots, %d over the knot cap)."),
				ElkJsVersion,
				Result.PositionedNodes,
				Result.MeasuredPorts,
				Result.SubmittedPorts,
				Result.EdgesWithRoutes,
				Result.SubmittedEdges,
				Result.MaterializedRoutes,
				Result.CreatedKnots,
				Result.KnotLimitRejections
			)
		);
	}

	UEdGraph& Graph;
	const K2::FGraphGeometrySnapshot& Geometry;
	const UFormatterSettings& Settings;
	FElkProblem Problem;
	FElkLayoutResult Result;
};
} // namespace ElkLayoutAdapterPrivate

const TCHAR* DescribeBoundedProcessStatus(const EBoundedProcessStatus Status) noexcept
{
	switch (Status)
	{
		case EBoundedProcessStatus::Exited:
			return TEXT("exited");
		case EBoundedProcessStatus::LaunchFailed:
			return TEXT("launch_failed");
		case EBoundedProcessStatus::TimedOut:
			return TEXT("timed_out");
	}
	return TEXT("unknown");
}

FBoundedProcessResult RunBoundedProcess(const FBoundedProcessRequest& Request)
{
	using namespace ElkLayoutAdapterPrivate;
	FBoundedProcessResult Result;
	FBoundedChildPipe StdOut;
	FBoundedChildPipe StdErr;
	if (StdOut.GetState() == EBoundedPipeState::Unavailable || StdErr.GetState() == EBoundedPipeState::Unavailable)
	{
		return Result;
	}
	FProcHandle Process = LaunchBoundedProcess(Request, StdOut, StdErr, Result.ProcessId);
	if (!Process.IsValid()) { return Result; }
	Result.Status = WaitForBoundedProcess(Process, Request.TimeoutSeconds, StdOut, StdErr);
	FinishBoundedProcess(Process, Result);
	Result.StdOut = StdOut.ToText();
	Result.StdErr = StdErr.ToText();
	return Result;
}

FElkLayoutResult RunElkLayeredLayout(
	UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry, const UFormatterSettings& Settings, const FString& ArtifactDirectory
)
{ return ElkLayoutAdapterPrivate::FElkLayoutRun(Graph, Geometry, Settings).Run(ArtifactDirectory); }
} // namespace GraphFormatter::Benchmark
